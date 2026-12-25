#include "StreamingLevelSaveClassDefResolver.h"
#include "StreamingLevelSaveSubsystem.h"
#include "StreamingLevelSaveWorldSubsystem.h"
#include "WorldPartition/WorldPartitionSubsystem.h"
#include "WorldPartition/WorldPartitionStreamingSource.h"
#include "GameFramework/PlayerController.h"
#include "TimerManager.h"
#include "StreamingLevelSaveInterface.h"
#include "StreamingLevelSaveSettings.h"
#include "Components/PrimitiveComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/MovementComponent.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionRuntimeCell.h"
#include "Algo/BinarySearch.h"

using FInterface = IStreamingLevelSaveInterface;

using FRegistry = UStreamingLevelSaveWorldSubsystem;

const ULevel* FRegistry::ResolveLevel(const AActor* Actor, const UStreamingLevelSaveComponent* Component, const ULevel* Previous) const
{
	const UWorld* World = Actor->GetWorld();
	if (!World) return nullptr;
	const ULevel* Physical = Actor->GetLevel();
	const bool bHasCell = Physical && Physical->GetWorldPartitionRuntimeCell();
	if (!World->GetWorldPartition() && !bHasCell && SpatialCells.IsEmpty())
	{
		if (Physical != World->PersistentLevel) return Physical;
		if (Previous && Visible.Contains(Previous)) return Previous;
	}

	const FVector Position = Actor->GetActorLocation();
	const ULevel* Best = nullptr;
	double BestHeight = TNumericLimits<double>::Max(), BestArea = TNumericLimits<double>::Max();
	bool bBestUpperEdge = true;
	FString BestKey;
	if (IndexedRevision != Revision)
	{
		SpatialIndex.Reset(SpatialCells.Num());
		for (const auto& Pair : SpatialCells)
		{
			const auto& Cell = Pair.Value;
			if (!Cell.Bounds.IsValid) continue;
			const FBox WorldBounds = Cell.Bounds.TransformBy(Cell.Transform);
			const bool bUnboundedX = Cell.bIs2D && !FMath::IsNearlyZero(Cell.Transform.GetUnitAxis(EAxis::Z).X);
			SpatialIndex.Add({Pair.Key, bUnboundedX ? -TNumericLimits<double>::Max() : WorldBounds.Min.X,
				bUnboundedX ? TNumericLimits<double>::Max() : WorldBounds.Max.X, 0.});
		}
		SpatialIndex.Sort([](const auto& A, const auto& B) { return A.MinX < B.MinX; });
		double MaxX = -TNumericLimits<double>::Max();
		for (auto& Entry : SpatialIndex) Entry.PrefixMaxX = MaxX = FMath::Max(MaxX, Entry.MaxX);
		IndexedRevision = Revision;
	}
	const int32 End = Algo::UpperBoundBy(SpatialIndex, Position.X, &FSpatialIndexEntry::MinX);
	for (int32 Index = End - 1; Index >= 0 && SpatialIndex[Index].PrefixMaxX >= Position.X; --Index)
	{
		const auto& Entry = SpatialIndex[Index];
		if (Entry.MaxX < Position.X) continue;
		const ULevel* Candidate = Entry.Level;
		const auto& Cell = SpatialCells.FindChecked(Candidate);
		if (Candidate->GetWorld() != World || (Component && ((!Component->PreferredRuntimeGrid.IsNone() && Component->PreferredRuntimeGrid != Cell.Grid) ||
			(!Component->PreferredDataLayer.IsNone() && !Cell.Layers.Contains(Component->PreferredDataLayer))))) continue;
		const FVector Local = Cell.Transform.InverseTransformPosition(Position);
		const FBox& Box = Cell.Bounds;
		if (!Box.IsValid || !Box.IsInsideOrOnXY(Local) || (!Cell.bIs2D && (Local.Z < Box.Min.Z || Local.Z > Box.Max.Z))) continue;
		const double Height = FMath::Max3(0., Box.Min.Z - Local.Z, Local.Z - Box.Max.Z);
		const FVector Size = Box.GetSize();
		const double Area = Size.X * Size.Y;
		const bool bUpperEdge = Local.X == Box.Max.X || Local.Y == Box.Max.Y || (!Cell.bIs2D && Local.Z == Box.Max.Z);
		if (!Best || bUpperEdge < bBestUpperEdge || (bUpperEdge == bBestUpperEdge &&
			(Height < BestHeight || (Height == BestHeight && (Area < BestArea || (Area == BestArea && Cell.Key < BestKey))))))
		{
			Best = Candidate;
			BestHeight = Height;
			BestArea = Area;
			BestKey = Cell.Key;
			bBestUpperEdge = bUpperEdge;
		}
	}
	// The persistent level owns actors temporarily outside all loaded spatial cells.
	return Best ? Best : World->PersistentLevel;
}

const ULevel* FRegistry::GetRuntimeLevel(const AActor* Actor) const
{
	if (!IsValid(Actor)) return nullptr;
	const auto* Previous = Locations.Find(Actor);
	return ResolveLevel(Actor, Actor->FindComponentByClass<UStreamingLevelSaveComponent>(), Previous ? Previous->Get() : nullptr);
}

void FRegistry::RegisterRuntimeComponent(UStreamingLevelSaveComponent* Component)
{
	AActor* Owner = Component->GetOwner();
	if (!IsValid(Owner) || Owner->GetWorld() != GetWorld() || !Ready()) return;
	RuntimeComponents.Add(Component);
	FGuid& Id = ActorIds.FindOrAdd(Owner);
	if (!Id.IsValid()) Id = FGuid::NewGuid();
	Component->InstanceId = Id;
	LiveActors.Add(Id, Owner);
	if (const auto* Data = PendingRestore.FindRef(Owner))
	{
		Component->PreferredRuntimeGrid = Data->PreferredRuntimeGrid;
		Component->PreferredDataLayer = Data->PreferredDataLayer;
		ApplyRuntimeData(Owner, *Data);
		PendingRestore.Remove(Owner);
	}
}

void FRegistry::UnregisterRuntimeComponent(UStreamingLevelSaveComponent* Component)
{
	if (!RuntimeComponents.Remove(Component)) return;
	AActor* Owner = Component->GetOwner();
	if (!Owner) return;
	TInlineComponentArray<UStreamingLevelSaveComponent*> Components(Owner);
	for (auto* Other : Components) if (RuntimeComponents.Contains(Other)) return;
	Waiting.Remove(Owner);
	if (const auto* Id = ActorIds.Find(Owner)) LiveActors.Remove(*Id);
	ActorIds.Remove(Owner);
	Locations.Remove(Owner);
}

void FRegistry::RefreshAssignments(FGroups& Groups)
{
	TMap<AActor*, UStreamingLevelSaveComponent*> Owners;
	for (const auto Weak : RuntimeComponents.Array())
	{
		auto* Component = Weak.Get();
		if (!IsValid(Component) || !IsValid(Component->GetOwner())) continue;
		auto*& Chosen = Owners.FindOrAdd(Component->GetOwner());
		if (!Chosen || (Component->bSave != Chosen->bSave ? Component->bSave : Component->GetFName().LexicalLess(Chosen->GetFName())))
			Chosen = Component;
	}
	for (const auto& Pair : Owners)
	{
		auto* Actor = Pair.Key;
		auto* Component = Pair.Value;
		auto& Location = Locations.FindOrAdd(Actor);
		const ULevel* Level = ResolveLevel(Actor, Component, Location.Get());
		if (Actor->Implements<UStreamingLevelSaveInterface>())
		{
			const ULevel* Explicit = FInterface::Execute_GetAssociateLevel(Actor);
			if (IsValid(Explicit) && Visible.Contains(Explicit) && Explicit->GetWorld() == Actor->GetWorld()) Level = Explicit;
		}
		if (!IsValid(Actor) || !IsValid(Component)) continue;
		auto& Current = Locations.FindOrAdd(Actor);
		Current = Level;
		if (Level) Groups.Add(Level, Component);
	}
}

UClass* UStreamingLevelSaveSubsystem::ResolveRuntimeActorClass(const FStreamingLevelSaveRuntimeData& Data)
{
	if (!Data.ActorDefinition.IsNull())
	{
		const auto Settings = GetDefault<UStreamingLevelSaveSettings>();
		if (const auto Resolver = Settings->GetResolverCDO())
		{
			const auto LoadedActorDef = Data.ActorDefinition.LoadSynchronous();
			if (IsValid(LoadedActorDef))
			{
				const auto Class = Resolver->ResolveStreamingActorClass(LoadedActorDef);
				if (IsValid(Class))
				{
					return Class;
				}
			}
		}
	}

	return Data.ActorClass.LoadSynchronous();
}

bool FRegistry::StoreRuntimeActor(UStreamingLevelSaveComponent* Marker, FStreamingLevelSaveRuntimeData& Data)
{
	AActor* Actor = Marker->GetOwner();
	Data.InstanceId = ActorIds.FindRef(Actor);
	if (!Data.InstanceId.IsValid()) return false;
	Data.PreferredRuntimeGrid = Marker->PreferredRuntimeGrid;
	Data.PreferredDataLayer = Marker->PreferredDataLayer;
	if (!StoreObject(Actor, Data.AdditionalData) || !StoreComponents(Actor, Data.Components) || !IsValid(Actor)) return false;
	const auto Settings = GetDefault<UStreamingLevelSaveSettings>();
	if (const auto Resolver = Settings->GetResolverCDO())
	{
		Data.ActorDefinition = Resolver->GetStreamingActorDefinition(Actor);
	}
	Data.ActorClass = Actor->GetClass();
	Data.SavedName = Actor->GetFName();
	Data.ActorTransform = Actor->GetActorTransform();
	Data.ActorVelocity = Actor->GetVelocity();
	if (auto* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent()))
	{
		Data.bHasPhysicsState = true;
		Data.bSimulatingPhysics = Root->IsSimulatingPhysics();
		if (const auto* Pending = Waiting.Find(Actor))
		{
			Data.bSimulatingPhysics = true;
			Data.ActorVelocity = Pending->Velocity;
			Data.AngularVelocity = Pending->AngularVelocity;
			Data.bRigidBodyAwake = Pending->bAwake;
			return true;
		}
		if (!Data.bSimulatingPhysics) return true;
		Data.bRigidBodyAwake = Root->IsAnyRigidBodyAwake();
		Data.AngularVelocity = Root->GetPhysicsAngularVelocityInDegrees();
	}
	return true;
}

void FRegistry::ApplyRuntimeData(AActor* Actor, const FStreamingLevelSaveRuntimeData& Data)
{
	RestoreComponents(Actor, Data.Components);
	if (IsValid(Actor)) RestoreObject(Actor, &Data.AdditionalData);
	if (IsValid(Actor)) RestorePhysics(Actor, Data);
}

void FRegistry::RestorePhysics(AActor* Actor, const FStreamingLevelSaveRuntimeData& Data)
{
	auto* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent());
	if (Root && Data.bHasPhysicsState)
	{
		// Some constructors and custom load handlers enable simulation. Enforce
		// the hold after initialization as well as before finishing the spawn.
		if (Root->IsSimulatingPhysics()) Root->SetSimulatePhysics(false);
		if (Data.bSimulatingPhysics)
		{
			Waiting.Add(Actor, { Data.ActorVelocity, Data.AngularVelocity, Data.bRigidBodyAwake });
			auto& Timers = GetWorld()->GetTimerManager();
			if (!Timers.IsTimerActive(PhysicsTimer))
				Timers.SetTimer(PhysicsTimer, this, &ThisClass::ActivateNearby,
					FMath::Max(0.05f, GetDefault<UStreamingLevelSaveSettings>()->PhysicsActivationInterval), true);
			return;
		}
	}
	if (auto* Movement = Actor->FindComponentByClass<UMovementComponent>())
	{
		Movement->Velocity = Data.ActorVelocity;
		Movement->UpdateComponentVelocity();
	}
	else if (auto* Scene = Actor->GetRootComponent()) Scene->ComponentVelocity = Data.ActorVelocity;
}

bool FRegistry::IsPhysicsRestorePending(AActor* Actor) const
{
	const auto* Entry = PendingRestore.FindRef(Actor);
	return Waiting.Contains(Actor) || (Entry && Entry->bSimulatingPhysics);
}

void FRegistry::ActivateNearby()
{
	UWorld* World = GetWorld();
	const double Radius = GetDefault<UStreamingLevelSaveSettings>()->PhysicsActivationRadius;
	TArray<FVector, TInlineAllocator<4>> Players;
	for (auto It = World->GetPlayerControllerIterator(); It; ++It)
		if (const auto* Controller = It->Get())
			if (APawn* Pawn = Controller->GetPawn()) Players.Add(Pawn->GetActorLocation());

	auto* WP = World->GetWorldPartition() ? World->GetSubsystem<UWorldPartitionSubsystem>() : nullptr;
	TArray<TWeakObjectPtr<AActor>> Candidates;
	Waiting.GenerateKeyArray(Candidates);
	for (const auto& Weak : Candidates)
	{
		auto* Actor = Weak.Get();
		auto* Root = Actor ? Cast<UPrimitiveComponent>(Actor->GetRootComponent()) : nullptr;
		if (!IsValid(Root)) { Waiting.Remove(Weak); continue; }
		const FVector P = Actor->GetActorLocation();
		if (Radius > 0 && !Players.ContainsByPredicate([&](const FVector& V){ return FVector::DistSquared(P,V) <= Radius * Radius; })) continue;
		if (WP && Radius > 0)
		{
			FWorldPartitionStreamingQuerySource Query(P);
			Query.bUseGridLoadingRange = false;
			Query.Radius = FMath::Max(1.f, float(Root->Bounds.SphereRadius));
			Query.bIncludeAnyDataLayer = true;
			if (!WP->IsStreamingCompleted(EWorldPartitionRuntimeCellState::Activated, { Query }, false)) continue;
		}
		if (!Waiting.Contains(Weak)) continue;
		Root->SetSimulatePhysics(true);
		FPendingPhysics State;
		if (!IsValid(Root) || !Root->IsSimulatingPhysics() || !Waiting.RemoveAndCopyValue(Weak, State)) continue;
		Root->SetPhysicsLinearVelocity(State.Velocity);
		Root->SetPhysicsAngularVelocityInDegrees(State.AngularVelocity);
		if (State.bAwake) Root->WakeAllRigidBodies();
		else Root->PutAllRigidBodiesToSleep();
	}
	if (Waiting.IsEmpty()) World->GetTimerManager().ClearTimer(PhysicsTimer);
}

void FRegistry::RestoreRuntimeActors(const ULevel* Level, FStreamingLevelSaveData& Data)
{
	TArray<TPair<TWeakObjectPtr<AActor>, int32>> Spawned;
	TArray<FStreamingLevelSaveRuntimeData> Failed;
	for (int32 Index = 0; Index < Data.RuntimeActorsSaveDatas.Num(); ++Index)
	{
		auto& Entry = Data.RuntimeActorsSaveDatas[Index];
		if (!Entry.InstanceId.IsValid()) { Failed.Add(Entry); continue; }
		if (const auto* Live = LiveActors.Find(Entry.InstanceId); Live && Live->IsValid()) continue;
		UClass* Class = UStreamingLevelSaveSubsystem::ResolveRuntimeActorClass(Entry);
		FActorSpawnParameters Params;
		Params.bDeferConstruction = true;
		Params.OverrideLevel = Level->GetWorld()->PersistentLevel;
		Params.Name = Entry.SavedName;
		Params.NameMode = FActorSpawnParameters::ESpawnActorNameMode::Requested;
		Params.TransformScaleMethod = ESpawnActorScaleMethod::OverrideRootScale;
		Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
		AActor* Actor = Class ? Level->GetWorld()->SpawnActor(Class, &Entry.ActorTransform, Params) : nullptr;
		if (!IsValid(Actor)) { Failed.Add(Entry); continue; }
		LiveActors.Add(Entry.InstanceId, Actor);
		ActorIds.Add(Actor, Entry.InstanceId);
		Locations.FindOrAdd(Actor) = Level;
		PendingRestore.Add(Actor, &Entry);
		Spawned.Emplace(Actor, Index);
	}
	for (const auto& Pair : Spawned)
	{
		auto* Actor = Pair.Key.Get();
		const auto& Entry = Data.RuntimeActorsSaveDatas[Pair.Value];
		if (Actor)
		{
			if (auto* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent()); Root && Root->IsSimulatingPhysics()) Root->SetSimulatePhysics(false);
			if (Actor->Implements<UStreamingLevelSaveInterface>() && Entry.AdditionalData.IsValid() && !Entry.AdditionalData.GetPtr<FStreamingSaveDelta>())
				FInterface::Execute_PrepareForStreamingRestore(Actor, Entry.AdditionalData);
			if (!IsValid(Actor)) continue;
			Actor->FinishSpawning(Entry.ActorTransform, true);
			if (!IsValid(Actor)) continue;
			auto* Marker = Actor->FindComponentByClass<UStreamingLevelSaveComponent>();
			if (!Marker)
			{
				Marker = NewObject<UStreamingLevelSaveComponent>(Actor);
				Actor->AddInstanceComponent(Marker);
				Marker->RegisterComponent();
			}
			if (PendingRestore.Contains(Actor)) RegisterRuntimeComponent(Marker);
			if (IsValid(Actor) && Waiting.Contains(Actor))
				if (auto* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent()); Root && Root->IsSimulatingPhysics()) Root->SetSimulatePhysics(false);
		}
	}
	if (!Failed.IsEmpty())
		UE_LOG(LogTemp, Warning, TEXT("StreamingLevelSave: retained %d unspawned records for %s"), Failed.Num(), *GetNameSafe(Level));
	Data.RuntimeActorsSaveDatas = MoveTemp(Failed);
}
