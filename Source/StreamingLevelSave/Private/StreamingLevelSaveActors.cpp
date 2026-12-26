#include "StreamingLevelSaveClassDefResolver.h"
#include "StreamingLevelSaveSubsystem.h"
#include "StreamingLevelSaveWorldSubsystem.h"
#include "TimerManager.h"
#include "StreamingLevelSaveInterface.h"
#include "StreamingLevelSaveSettings.h"
#include "Components/PrimitiveComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/MovementComponent.h"
#include "GameFramework/WorldSettings.h"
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

	// Ignore non-colliding visuals and independent child actors. A scene root
	// may be an authored pivot well outside the simulated object.
	const FBox Collision = Actor->GetComponentsBoundingBox(false, false);
	const FVector Position = Collision.IsValid ? Collision.GetCenter() : Actor->GetActorLocation();
	const auto Query = Component && Component->bSave && Component->bAffectCellBounds ? ECellQuery::Nearest : ECellQuery::Owner;
	const auto* Level = FindCell(Position, Component, Query);
	return Level ? Level : World->PersistentLevel;
}

void FRegistry::UpdateCellBounds() const
{
	if (!bBoundsDirty) return;
	bBoundsDirty = false;
	for (const auto& Pair : SpatialCells)
	{
		const auto& Cell = Pair.Value;
		Cell.DynamicBounds = Cell.Bounds;
		Cell.DynamicBounds.Min.Z = Cell.OriginalHeight().Min.Z;
		Cell.DynamicBounds.Max.Z = Cell.OriginalHeight().Max.Z;
	}
	// Contributors only consult the original bounds. Iteration order cannot change the result.
	for (const auto Weak : RuntimeComponents)
	{
		const auto* Marker = Weak.Get();
		if (!Marker || !Marker->bAffectCellBounds || !Marker->bSave || !IsValid(Marker->GetOwner())) continue;
		const FBox Box = Marker->GetOwner()->GetComponentsBoundingBox(false, false);
		if (!Box.IsValid) continue;
		const auto* Level = FindCell(Box.GetCenter(), Marker, ECellQuery::Nearest);
		if (!Level) continue;
		const auto& Cell = SpatialCells.FindChecked(Level);
		const FBox Local = Box.InverseTransformBy(Cell.Transform);
		Cell.DynamicBounds.Min.Z = FMath::Min(Cell.DynamicBounds.Min.Z, Local.Min.Z);
		Cell.DynamicBounds.Max.Z = FMath::Max(Cell.DynamicBounds.Max.Z, Local.Max.Z);
	}
}

const ULevel* FRegistry::FindCell(const FVector& Position, const UStreamingLevelSaveComponent* Component, ECellQuery Query) const
{
	if (Query != ECellQuery::Nearest) UpdateCellBounds();
	const auto* World = GetWorld();
	const auto* Settings = GetDefault<UStreamingLevelSaveSettings>();
	const auto Mode = Settings->RuntimeCellBoundsMode;
	const double ZOffset = FMath::Max(0.f, Settings->RuntimeCellZOffset);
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
			// A tilted cell's local Z can affect world X. Keep this index independent of mode and padding.
			const bool bUnboundedX = !FMath::IsNearlyZero(Cell.Transform.GetUnitAxis(EAxis::Z).X);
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
		if (!Box.IsValid || !Box.IsInsideOrOnXY(Local)) continue;
		const bool bUseZ = Query == ECellQuery::Checkpoint || Mode == EStreamingLevelSaveBoundsMode::Force3D ||
			(Mode == EStreamingLevelSaveBoundsMode::Auto && !Cell.bIs2D);
		if (Query != ECellQuery::Nearest && bUseZ &&
			(Local.Z < Cell.DynamicBounds.Min.Z - ZOffset || Local.Z > Cell.DynamicBounds.Max.Z + ZOffset)) continue;
		// Dynamic bounds decide eligibility. Always rank using the original vertical interval.
		const FBox& ZBounds = Cell.OriginalHeight();
		const double Height = FMath::Max3(0., ZBounds.Min.Z - Local.Z, Local.Z - ZBounds.Max.Z);
		const FVector Size = Box.GetSize();
		const double Area = Size.X * Size.Y;
		const bool bUpperEdge = Local.X == Box.Max.X || Local.Y == Box.Max.Y || (bUseZ && Local.Z == ZBounds.Max.Z);
		// A matching unexpanded cell wins over one reached only by Z padding.
		if (!Best || Height < BestHeight || (Height == BestHeight &&
			(bUpperEdge < bBestUpperEdge || (bUpperEdge == bBestUpperEdge && (Area < BestArea || (Area == BestArea && Cell.Key < BestKey))))))
		{
			Best = Candidate;
			BestHeight = Height;
			BestArea = Area;
			BestKey = Cell.Key;
			bBestUpperEdge = bUpperEdge;
		}
	}
	return Best;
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
	if (Component->bAffectCellBounds) bBoundsDirty = true;
	TrackItem(Component);
	if (const auto* Data = PendingRestore.FindRef(Owner))
	{
		Component->PreferredRuntimeGrid = Data->PreferredRuntimeGrid;
		Component->PreferredDataLayer = Data->PreferredDataLayer;
		if (auto* State = Recovery.Find(Owner))
			if (const auto* Point = Data->PhysicsCheckpoint.GetPtr<FStreamingPhysicsCheckpoint>())
				State->Checkpoint = *Point;
		ApplyRuntimeData(Owner, *Data);
		PendingRestore.Remove(Owner);
	}
}

void FRegistry::UnregisterRuntimeComponent(UStreamingLevelSaveComponent* Component)
{
	if (!RuntimeComponents.Remove(Component)) return;
	if (Component->bAffectCellBounds) bBoundsDirty = true;
	AActor* Owner = Component->GetOwner();
	if (!Owner) return;
	TInlineComponentArray<UStreamingLevelSaveComponent*> Components(Owner);
	for (auto* Other : Components) if (RuntimeComponents.Contains(Other)) return;
	Recovery.Remove(Owner);
	if (const auto* Id = ActorIds.Find(Owner)) LiveActors.Remove(*Id);
	ActorIds.Remove(Owner);
	Locations.Remove(Owner);
}

void FRegistry::RefreshAssignments(FGroups& Groups, const ULevel* Removing)
{
	// Include the latest collision, even if a construction script changed a mesh without notifying us.
	bBoundsDirty = true;
	UpdateCellBounds();
	const auto* Departing = SpatialCells.Find(Removing);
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
		// Never take an item back from another visible cell. Commit the fallback only on unload.
		if (Departing && Level == GetWorld()->PersistentLevel && Component->bSave && Component->bTrackSafeLocation)
		{
			const auto* State = Recovery.Find(Actor);
			if (State && State->Checkpoint.CellKey == Departing->Key)
			{
				Groups.Add(Removing, FAssignment{Component, true});
				continue;
			}
		}
		if (Level) Groups.Add(Level, FAssignment{Component, false});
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
	if (Marker->bTrackSafeLocation)
		if (const auto* State = Recovery.Find(Actor); State && !State->Checkpoint.CellKey.IsEmpty())
			Data.PhysicsCheckpoint = FInstancedStruct::Make<FStreamingPhysicsCheckpoint>(State->Checkpoint);
	if (auto* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent()))
	{
		Data.bHasPhysicsState = true;
		Data.bSimulatingPhysics = Root->IsSimulatingPhysics();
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
}

void FRegistry::RestorePhysics(AActor* Actor, const FStreamingLevelSaveRuntimeData& Data)
{
	auto* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent());
	if (Root && Data.bHasPhysicsState)
	{
		if (Root->IsSimulatingPhysics() != Data.bSimulatingPhysics) Root->SetSimulatePhysics(Data.bSimulatingPhysics);
		if (Data.bSimulatingPhysics && Root->IsSimulatingPhysics())
		{
			Root->SetPhysicsLinearVelocity(Data.ActorVelocity);
			Root->SetPhysicsAngularVelocityInDegrees(Data.AngularVelocity);
			if (Data.bRigidBodyAwake) Root->WakeAllRigidBodies();
			else Root->PutAllRigidBodiesToSleep();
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

void FRegistry::TrackItem(UStreamingLevelSaveComponent* Marker)
{
	AActor* Actor = Marker->GetOwner();
	if (!Marker->bTrackSafeLocation)
	{
		if (auto* State = Recovery.Find(Actor); State && State->Marker == Marker) Recovery.Remove(Actor);
		return;
	}
	auto& State = Recovery.FindOrAdd(Actor);
	if (State.Marker != Marker)
	{
		State.Marker = Marker;
		State.Spawn = Actor->GetActorTransform();
	}
	auto& Timers = GetWorld()->GetTimerManager();
	if (!Timers.IsTimerActive(RecoveryTimer))
	{
		FTimerManagerTimerParameters Params;
		Params.bLoop = Params.bMaxOncePerFrame = true;
		Params.FirstDelay = 0.f;
		Timers.SetTimer(RecoveryTimer, this, &ThisClass::SampleItems, 0.5f, Params);
	}
}

void FRegistry::SampleItems()
{
	const double KillZ = GetWorld()->GetWorldSettings()->KillZ;
	for (auto It = Recovery.CreateIterator(); It; ++It)
	{
		auto& State = It.Value();
		auto* Actor = It.Key().Get();
		auto* Marker = State.Marker.Get();
		if (!Actor || !Marker || !Marker->bTrackSafeLocation) { It.RemoveCurrent(); continue; }
		auto* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent());
		if (!Marker->bSave || !IsValid(Root) || !Root->IsSimulatingPhysics()) continue;
		auto& Point = State.Checkpoint;
		// Wait for the actual mesh and collision. Never move a new item or replace a loaded pose here.
		if (!State.bInitialized)
		{
			State.bInitialized = true;
			if (Point.CellKey.IsEmpty())
			{
				State.Spawn.SetScale3D(Actor->GetActorScale3D());
				const FVector Start = Root->CalcBounds(State.Spawn).Origin;
				if (const auto* Level = FindCell(Start, Marker, ECellQuery::Checkpoint);
					Level && State.Spawn.GetLocation().Z > KillZ)
				{
					Point.Transform = State.Spawn;
					Point.CellKey = SpatialCells.FindChecked(Level).Key;
				}
				else if (const auto* Column = FindCell(Start, Marker, ECellQuery::Nearest))
				{
					const auto& Cell = SpatialCells.FindChecked(Column);
					if (FindLanding(Cell, Actor, State.Spawn, Point.Transform)) Point.CellKey = Cell.Key;
				}
			}
		}
		const auto Pose = Actor->GetActorTransform();
		if (Pose.GetLocation().Z <= KillZ || (!Point.CellKey.IsEmpty() && Point.Transform.Equals(Pose, 0.01))) continue;
		if (Root->GetPhysicsLinearVelocity().Z < -300.) continue;
		const FBox Bounds = Actor->GetComponentsBoundingBox(false, false);
		if (const auto* Level = FindCell(Bounds.IsValid ? Bounds.GetCenter() : Root->Bounds.Origin, Marker, ECellQuery::Checkpoint))
		{
			Point.Transform = Pose;
			Point.CellKey = SpatialCells.FindChecked(Level).Key;
		}
	}
	if (Recovery.IsEmpty()) GetWorld()->GetTimerManager().ClearTimer(RecoveryTimer);
}

bool FRegistry::FindLanding(const FSpatialCell& Cell, AActor* Actor, const FTransform& Pose, FTransform& Out) const
{
	auto* Root = CastChecked<UPrimitiveComponent>(Actor->GetRootComponent());
	const auto Body = Root->CalcBounds(Pose);
	if (Body.BoxExtent.GetMin() <= UE_SMALL_NUMBER) return false;
	const FBox Column = Cell.DynamicBounds.TransformBy(Cell.Transform);
	const double Margin = FMath::Max(0.f, GetDefault<UStreamingLevelSaveSettings>()->RuntimeCellZOffset) + Body.BoxExtent.Z + 1.;
	const FVector Start(Body.Origin.X, Body.Origin.Y, Column.Max.Z + Margin);
	const FVector End(Body.Origin.X, Body.Origin.Y, Column.Min.Z - Margin);
	const auto Shape = FCollisionShape::MakeBox(Body.BoxExtent);
	const FCollisionQueryParams Params(SCENE_QUERY_STAT(SLSLanding), false, Actor);
	TArray<FHitResult> Hits;
	GetWorld()->SweepMultiByObjectType(Hits, Start, End, FQuat::Identity, FCollisionObjectQueryParams::AllObjects, Shape, Params);
	for (const auto& Hit : Hits)
	{
		const auto* Ground = Hit.GetComponent();
		if (!IsValid(Ground) || Hit.bStartPenetrating || Hit.ImpactNormal.Z < 0.5 || Cast<APawn>(Hit.GetActor()) ||
			!Ground->IsPhysicsCollisionEnabled() || Ground->IsSimulatingPhysics() ||
			Ground->GetCollisionResponseToChannel(Root->GetCollisionObjectType()) != ECR_Block ||
			Root->GetCollisionResponseToChannel(Ground->GetCollisionObjectType()) != ECR_Block) continue;
		const FVector Center = Hit.Location + FVector::UpVector * 0.5;
		const FVector Target = Pose.GetLocation() + Center - Body.Origin;
		if (Target.Z <= GetWorld()->GetWorldSettings()->KillZ ||
			GetWorld()->OverlapBlockingTestByChannel(Center, FQuat::Identity, Root->GetCollisionObjectType(), Shape,
				Params, FCollisionResponseParams(Root->GetCollisionResponseToChannels()))) return false;
		Out = Pose;
		Out.SetLocation(Target);
		return true;
	}
	return false;
}

bool FRegistry::RecoverPhysicsActor(AActor* Actor)
{
	if (bCapturing || !Ready() || Actor->IsActorBeingDestroyed()) return false;
	auto* State = Recovery.Find(Actor);
	const double Now = GetWorld()->GetTimeSeconds();
	if (!State || Now < State->RetryAfter) return false;
	auto* Marker = State->Marker.Get();
	auto* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent());
	if (!Marker || !Marker->bSave || !Marker->bTrackSafeLocation || !IsValid(Root) || !Root->IsSimulatingPhysics()) return false;

	UpdateCellBounds();
	const auto& Point = State->Checkpoint;
	FTransform Pose = Point.CellKey.IsEmpty() ? State->Spawn : Point.Transform;
	Pose.SetScale3D(Actor->GetActorScale3D());
	if (!Pose.IsValid()) return false;
	const FSpatialCell* Cell = nullptr;
	if (Point.CellKey.IsEmpty())
	{
		if (const auto* Level = FindCell(Root->CalcBounds(Pose).Origin, Marker, ECellQuery::Nearest))
			Cell = SpatialCells.Find(Level);
	}
	else
	{
		for (const auto& Pair : SpatialCells)
			if (Pair.Value.Key == Point.CellKey) { Cell = &Pair.Value; break; }
	}
	FTransform Target;
	if (!Cell || !FindLanding(*Cell, Actor, Pose, Target)) return false;
	const FString Key = Cell->Key;
	State->RetryAfter = Now + 2.;
	// Teleports can fire overlaps and unregister the actor. Do not retain pointers into the registry.
	if (!Actor->SetActorLocationAndRotation(Target.GetLocation(), Target.GetRotation(), false, nullptr, ETeleportType::TeleportPhysics)
		&& !Actor->GetActorLocation().Equals(Target.GetLocation())) return false;
	State = Recovery.Find(Actor);
	if (!State || !IsValid(Actor) || !IsValid(Root) || Actor->GetRootComponent() != Root) return false;
	State->Checkpoint.Transform = Target;
	State->Checkpoint.CellKey = Key;
	Root->SetPhysicsLinearVelocity(FVector::ZeroVector);
	Root->SetPhysicsAngularVelocityInDegrees(FVector::ZeroVector);
	Root->ComponentVelocity = FVector::ZeroVector;
	Root->PutAllRigidBodiesToSleep();
	return true;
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
			// BeginPlay can assign a mesh or change simulation after component registration.
			if (IsValid(Actor)) RestorePhysics(Actor, Entry);
		}
	}
	if (!Failed.IsEmpty())
		UE_LOG(LogTemp, Warning, TEXT("StreamingLevelSave: retained %d unspawned records for %s"), Failed.Num(), *GetNameSafe(Level));
	Data.RuntimeActorsSaveDatas = MoveTemp(Failed);
}
