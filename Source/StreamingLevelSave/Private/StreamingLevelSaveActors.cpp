#include "StreamingLevelSaveSubsystem.h"
#include "StreamingLevelSaveInterface.h"
#include "StreamingLevelSaveLibrary.h"
#include "Components/PrimitiveComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PawnMovementComponent.h"
#include "GameFramework/MovementComponent.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionRuntimeCell.h"
#include "Misc/ScopeExit.h"
#include "Algo/BinarySearch.h"

using FLibrary = UStreamingLevelSaveLibrary;
using FInterface = IStreamingLevelSaveInterface;

namespace
{
	bool PutUnique(TMap<FGuid, FInstancedStruct>& Values, const FGuid& Id, FInstancedStruct&& Value, const UObject* Source)
	{
		if (Values.Contains(Id))
		{
			UE_LOG(LogTemp, Error, TEXT("StreamingLevelSave: duplicate ID %s on %s"), *Id.ToString(), *GetPathNameSafe(Source));
			return false;
		}
		Values.Add(Id, MoveTemp(Value));
		return true;
	}

	// Old releases hashed the PIE package prefix into IDs. Try the current path,
	// standalone path and the common single-instance PIE path during migration.
	TArray<FGuid, TInlineAllocator<3>> LegacyIds(const UObject* Object)
	{
		const FString Raw = Object->GetPathName();
		const FString Package = Object->GetTypedOuter<ULevel>()->GetOutermost()->GetName();
		const FString Clean = UWorld::RemovePIEPrefix(Package);
		const FString Suffix = Raw.Mid(Package.Len());
		const FString PIE = FPaths::GetPath(Clean) / (TEXT("UEDPIE_0_") + FPaths::GetCleanFilename(Clean));
		return { FGuid::NewDeterministicGuid(Raw), FGuid::NewDeterministicGuid(Clean + Suffix), FGuid::NewDeterministicGuid(PIE + Suffix) };
	}

	const FInstancedStruct* FindData(const UObject* Object, const FGuid& Id, const TMap<FGuid, FInstancedStruct>& Values)
	{
		if (const auto* Value = Values.Find(Id)) return Value;
		if (!Values.IsEmpty() && Object->GetTypedOuter<ULevel>())
			for (const FGuid& Old : LegacyIds(Object)) if (const auto* Value = Values.Find(Old)) return Value;
		return nullptr;
	}
}

bool UStreamingLevelSaveSubsystem::IsPlacedActor(const AActor* Actor) const
{
	if (!IsValid(Actor) || FLibrary::IsRuntimeObject(Actor) || Actor->IsTemplate() || !Actor->GetWorld()) return false;
	const ULevel* Level = Actor->GetLevel();
	if (!Level) return false;
	const auto* Cell = Cast<UWorldPartitionRuntimeCell>(Level->GetWorldPartitionRuntimeCell());
	if (Cell)
	{
#if WITH_EDITOR
		if (!Actor->GetIsSpatiallyLoaded()) return false;
#endif
		return Cell->IsSpatiallyLoaded() && !Cell->GetIsHLOD();
	}
	return !Actor->GetWorld()->GetWorldPartition();
}

const ULevel* UStreamingLevelSaveSubsystem::ResolveLevel(const AActor* Actor, const UStreamingLevelSaveComponent* Component, const ULevel* Previous) const
{
	const UWorld* World = Actor->GetWorld();
	if (!World) return nullptr;
	const ULevel* Physical = Actor->GetLevel();
	const bool bHasCell = Physical && Physical->GetWorldPartitionRuntimeCell();
	if (!World->GetWorldPartition() && !bHasCell && SpatialCells.IsEmpty())
	{
		if (Physical != World->PersistentLevel) return Physical;
		if (Previous && VisibleStreamingLevels.Contains(Previous)) return Previous;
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

const ULevel* UStreamingLevelSaveSubsystem::GetRuntimeLevel(const AActor* Actor) const
{
	if (!IsValid(Actor)) return nullptr;
	const auto* Previous = Locations.Find(Actor);
	return ResolveLevel(Actor, Actor->FindComponentByClass<UStreamingLevelSaveComponent>(), Previous ? Previous->Level.Get() : nullptr);
}

void UStreamingLevelSaveSubsystem::RegisterRuntimeComponent(UStreamingLevelSaveComponent* Component)
{
	AActor* Owner = Component->GetOwner();
	if (!IsValid(Owner) || !AcceptWorld(Owner->GetWorld())) return;
	RuntimeActorComponents.Add(Component);
	FGuid& Id = ActorIds.FindOrAdd(Owner);
	if (!Id.IsValid()) Id = FGuid::NewGuid();
	Component->InstanceId = Id;
	LiveActors.Add(Id, Owner);
	if (const auto* Data = PendingRestore.FindRef(Owner))
	{
		Component->bTickCheckCell = Data->bTickCheckCell;
		Component->PreferredRuntimeGrid = Data->PreferredRuntimeGrid;
		Component->PreferredDataLayer = Data->PreferredDataLayer;
		PendingRestore.Remove(Owner);
		ApplyRuntimeData(Owner, *Data);
	}
}

void UStreamingLevelSaveSubsystem::UnregisterRuntimeComponent(UStreamingLevelSaveComponent* Component)
{
	if (!RuntimeActorComponents.Remove(Component)) return;
	AActor* Owner = Component->GetOwner();
	if (!Owner) return;
	TInlineComponentArray<UStreamingLevelSaveComponent*> Components(Owner);
	for (auto* Other : Components) if (RuntimeActorComponents.Contains(Other)) return;
	if (const auto* Id = ActorIds.Find(Owner)) LiveActors.Remove(*Id);
	ActorIds.Remove(Owner);
	Locations.Remove(Owner);
}

void UStreamingLevelSaveSubsystem::Tick(float DeltaTime)
{
	if (!HasAuthority()) return;
	for (auto* Component : RuntimeActorComponents)
	{
		if (!IsValid(Component) || !Component->bTickCheckCell) continue;
		AActor* Owner = Component->GetOwner();
		if (!IsValid(Owner)) continue;
		auto& Location = Locations.FindOrAdd(Owner);
		const FVector Position = Owner->GetActorLocation();
		// Position catches teleports, attachments and movement without a reported velocity.
		if (Location.Revision != Revision || Position != Location.Position)
		{
			Location.Level = ResolveLevel(Owner, Component, Location.Level.Get());
			Location.Position = Position;
			Location.Revision = Revision;
		}
	}
}
TStatId UStreamingLevelSaveSubsystem::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(UStreamingLevelSaveSubsystem, STATGROUP_Tickables);
}

void UStreamingLevelSaveSubsystem::RefreshAssignments(TMultiMap<const ULevel*, UStreamingLevelSaveComponent*>& Groups)
{
	TMap<AActor*, UStreamingLevelSaveComponent*> Owners;
	for (auto* Component : RuntimeActorComponents.Array())
	{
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
		const ULevel* Level = ResolveLevel(Actor, Component, Location.Level.Get());
		if (Actor->Implements<UStreamingLevelSaveInterface>())
		{
			const ULevel* Explicit = FInterface::Execute_GetAssociateLevel(Actor);
			if (IsValid(Explicit) && VisibleStreamingLevels.Contains(Explicit) && Explicit->GetWorld() == Actor->GetWorld()) Level = Explicit;
		}
		if (!IsValid(Actor) || !IsValid(Component)) continue;
		auto& Current = Locations.FindOrAdd(Actor);
		Current.Level = Level;
		Current.Position = Actor->GetActorLocation();
		Current.Revision = Revision;
		if (Level) Groups.Add(Level, Component);
	}
}

void UStreamingLevelSaveSubsystem::StoreObjectUnsafe(UObject* Object, FInstancedStruct& Data)
{
	if (IsValid(Object) && Object->Implements<UStreamingLevelSaveInterface>()) Data = FInterface::Execute_GetSaveData(Object);
}
void UStreamingLevelSaveSubsystem::RestoreObjectUnsafe(UObject* Object, const FInstancedStruct& Data)
{
	if (IsValid(Object) && Object->Implements<UStreamingLevelSaveInterface>()) FInterface::Execute_LoadSaveData(Object, Data);
}

bool UStreamingLevelSaveSubsystem::StoreActorComponents(const AActor* Actor, TMap<FGuid, FInstancedStruct>& Values)
{
	if (!IsValid(Actor)) return true;
	TInlineComponentArray<UActorComponent*> Components(Actor);
	for (auto* Component : Components)
	{
		FGuid Id;
		if (!FLibrary::IsSaveInterfaceObject(Component, Id)) continue;
		FInstancedStruct Data;
		StoreObjectUnsafe(Component, Data);
		if (!PutUnique(Values, Id, MoveTemp(Data), Component)) return false;
	}
	return true;
}
void UStreamingLevelSaveSubsystem::RestoreActorComponents(const AActor* Actor, const TMap<FGuid, FInstancedStruct>& Values)
{
	if (!IsValid(Actor)) return;
	TInlineComponentArray<UActorComponent*> Components(Actor);
	for (auto* Component : Components)
	{
		FGuid Id;
		if (FLibrary::IsSaveInterfaceObject(Component, Id))
		{
			if (const auto* Found = FindData(Component, Id, Values)) RestoreObjectUnsafe(Component, *Found);
			else FInterface::Execute_PostLoadSaveData(Component);
		}
	}
}

bool UStreamingLevelSaveSubsystem::StorePersistentActors(const ULevel* Level, FStreamingLevelSaveData& Data)
{
	for (auto Actor : TArray(Level->Actors))
	{
		if (!IsPlacedActor(Actor) || Actor->IsActorBeingDestroyed()) continue;
		FGuid Id;
		if (FLibrary::IsSaveInterfaceObject(Actor, Id))
		{
			FInstancedStruct Value;
			StoreObjectUnsafe(Actor, Value);
			if (!IsValid(Actor)) continue;
			if (!PutUnique(Data.SaveDatas, Id, MoveTemp(Value), Actor)) return false;
			Data.PlacedTransforms.Add(Id, Actor->GetActorTransform());
		}
		if (!StoreActorComponents(Actor, Data.SaveDatas)) return false;
	}
	return true;
}

void UStreamingLevelSaveSubsystem::RestorePersistentActors(const ULevel* Level, FStreamingLevelSaveData& Data)
{
	const TSet<FGuid> Destroyed(Data.DestroyedActors);
	for (auto Actor : TArray(Level->Actors))
	{
		if (!IsPlacedActor(Actor) || Actor->IsActorBeingDestroyed()) continue;
		FGuid Id;
		const bool bActorData = FLibrary::IsSaveInterfaceObject(Actor, Id);
		if (bActorData)
		{
			bool bDestroyed = Destroyed.Contains(Id);
			if (!bDestroyed && !Destroyed.IsEmpty())
				for (const auto& Old : LegacyIds(Actor)) bDestroyed |= Destroyed.Contains(Old);
			if (bDestroyed) { Actor->Destroy(true); continue; }
			if (const auto* Transform = Data.PlacedTransforms.Find(Id); Transform && Actor->GetRootComponent() &&
				!Actor->GetActorTransform().Equals(*Transform)) Actor->SetActorTransform(*Transform, false, nullptr, ETeleportType::TeleportPhysics);
		}
		RestoreActorComponents(Actor, Data.SaveDatas);
		if (bActorData && IsValid(Actor))
		{
			if (const auto* Value = FindData(Actor, Id, Data.SaveDatas)) RestoreObjectUnsafe(Actor, *Value);
			else FInterface::Execute_PostLoadSaveData(Actor);
		}
	}
}

void UStreamingLevelSaveSubsystem::StoreRuntimeActor(AActor* Actor, FStreamingLevelSaveRuntimeData& Data)
{
	if (!IsValid(Actor)) return;
	Data = {};
	if (Actor->Implements<UStreamingLevelSaveInterface>()) StoreObjectUnsafe(Actor, Data.AdditionalData);
	else Data.AdditionalData = FLibrary::GetSaveDataInternal(Actor);
	if (!IsValid(Actor) || !StoreActorComponents(Actor, Data.Components)) return;
	Data.ActorClass = Actor->GetClass();
	Data.SavedName = Actor->GetFName();
	Data.ActorTransform = Actor->GetActorTransform();
	Data.ActorVelocity = Actor->GetVelocity();
	if (auto* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent()))
	{
		Data.bHasPhysicsState = true;
		Data.bSimulatingPhysics = Root->IsSimulatingPhysics();
		if (!Data.bSimulatingPhysics) return;
		Data.bRigidBodyAwake = Root->IsAnyRigidBodyAwake();
		Data.AngularVelocity = Root->GetPhysicsAngularVelocityInDegrees();
	}
}

bool UStreamingLevelSaveSubsystem::SaveLevelInternal(const ULevel* Level, bool bOnlyCollect,
	const TMultiMap<const ULevel*, UStreamingLevelSaveComponent*>& Groups, FStreamingLevelSaveData* Written)
{
	if (!IsValid(Level) || IsIgnored(Level)) return true;
	if (ActiveCaptures.Contains(Level)) return false;
	ActiveCaptures.Add(Level);
	ON_SCOPE_EXIT { ActiveCaptures.Remove(Level); };
	const FString Key = FLibrary::GetLevelName(Level);
	FStreamingLevelSaveData Data;
	if (!ReadCell(Key, Data)) return false;
	Data.SaveDatas.Reset();
	Data.PlacedTransforms.Reset();
	Data.RuntimeActorsSaveDatas.RemoveAll([this](const auto& Entry)
	{ const auto* Live = LiveActors.Find(Entry.InstanceId); return Live && Live->IsValid(); });
	const auto Unresolved = Data.RuntimeActorsSaveDatas;
	if (!StorePersistentActors(Level, Data)) return false;

	TArray<UStreamingLevelSaveComponent*> Components;
	Groups.MultiFind(Level, Components);
	TArray<TWeakObjectPtr<AActor>> Captured;
	for (auto* Component : Components)
	{
		if (!IsValid(Component) || !IsValid(Component->GetOwner())) continue;
		AActor* Owner = Component->GetOwner();
		if (Component->bSave)
		{
			FStreamingLevelSaveRuntimeData Entry;
			StoreRuntimeActor(Owner, Entry);
			if (!IsValid(Owner) || !IsValid(Component)) continue;
			Entry.InstanceId = ActorIds.FindRef(Owner);
			Entry.bTickCheckCell = Component->bTickCheckCell;
			Entry.PreferredRuntimeGrid = Component->PreferredRuntimeGrid;
			Entry.PreferredDataLayer = Component->PreferredDataLayer;
			if (Entry.ActorClass.IsNull() || !Entry.InstanceId.IsValid()) return false;
			Data.RuntimeActorsSaveDatas.Add(MoveTemp(Entry));
		}
		Captured.Add(Owner);
	}
	if (const auto* Current = TempSaveDatas.Find(Key))
		for (const FGuid& Id : Current->DestroyedActors) Data.DestroyedActors.AddUnique(Id);
	if (!WriteCell(Key, Data)) return false;
	FailedCaptures.Remove(Key);
	if (Written) *Written = Data;
	if (bOnlyCollect)
	{
		Data.RuntimeActorsSaveDatas = Unresolved;
		TempSaveDatas.Add(Key, MoveTemp(Data));
	}
	else
	{
		TempSaveDatas.Remove(Key);
		for (const auto& Owner : Captured) if (Owner.IsValid()) Owner->Destroy(true);
	}
	return true;
}

void UStreamingLevelSaveSubsystem::ApplyRuntimeData(AActor* Actor, const FStreamingLevelSaveRuntimeData& Data)
{
	RestoreActorComponents(Actor, Data.Components);
	if (Actor->Implements<UStreamingLevelSaveInterface>()) RestoreObjectUnsafe(Actor, Data.AdditionalData);
	else if (const auto* DefaultData = Data.AdditionalData.GetPtr<FObjectDefaultSaveData>()) DefaultData->LoadSaveData(Actor);
	if (!IsValid(Actor)) return;
	auto* Root = Cast<UPrimitiveComponent>(Actor->GetRootComponent());
	if (Root && Data.bHasPhysicsState && Root->IsSimulatingPhysics() != Data.bSimulatingPhysics) Root->SetSimulatePhysics(Data.bSimulatingPhysics);
	if (Root && Root->IsSimulatingPhysics())
	{
		Root->SetPhysicsLinearVelocity(Data.ActorVelocity);
		Root->SetPhysicsAngularVelocityInDegrees(Data.AngularVelocity);
		if (!Data.bRigidBodyAwake) Root->PutAllRigidBodiesToSleep();
		else Root->WakeAllRigidBodies();
	}
	else if (auto* Movement = Actor->FindComponentByClass<UMovementComponent>())
	{
		Movement->Velocity = Data.ActorVelocity;
		Movement->UpdateComponentVelocity();
	}
	else if (auto* Scene = Actor->GetRootComponent()) Scene->ComponentVelocity = Data.ActorVelocity;
}

void UStreamingLevelSaveSubsystem::RestoreRuntimeActors(const ULevel* Level, FStreamingLevelSaveData& Data)
{
	TArray<TPair<TWeakObjectPtr<AActor>, int32>> Spawned;
	TArray<FStreamingLevelSaveRuntimeData> Failed;
	for (int32 Index = 0; Index < Data.RuntimeActorsSaveDatas.Num(); ++Index)
	{
		auto& Entry = Data.RuntimeActorsSaveDatas[Index];
		if (!Entry.InstanceId.IsValid()) Entry.InstanceId = FGuid::NewDeterministicGuid(FLibrary::GetLevelName(Level) + FString::Printf(TEXT("/legacy/%d"), Index));
		if (const auto* Live = LiveActors.Find(Entry.InstanceId); Live && Live->IsValid()) continue;
		UClass* Class = Entry.ActorClass.LoadSynchronous();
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
		Locations.FindOrAdd(Actor).Level = Level;
		PendingRestore.Add(Actor, &Entry);
		Spawned.Emplace(Actor, Index);
	}
	for (const auto& Pair : Spawned)
	{
		auto* Actor = Pair.Key.Get();
		const auto& Entry = Data.RuntimeActorsSaveDatas[Pair.Value];
		if (Actor)
		{
			if (Actor->Implements<UStreamingLevelSaveInterface>()) FInterface::Execute_PrepareForStreamingRestore(Actor, Entry.AdditionalData);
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
		}
	}
	if (!Failed.IsEmpty())
		UE_LOG(LogTemp, Warning, TEXT("StreamingLevelSave: retained %d unspawned records for %s"), Failed.Num(), *GetNameSafe(Level));
	Data.RuntimeActorsSaveDatas = MoveTemp(Failed);
}

void UStreamingLevelSaveSubsystem::LoadLevelInternal(const ULevel* Level)
{
	const FString Key = FLibrary::GetLevelName(Level);
	const FString Old = FLibrary::GetLevelName(Level->GetOutermost()->GetName());
	if (FLibrary::IsSafePathSegment(Old)) LegacyFiles.Add(Key, Old);
	FStreamingLevelSaveData Data;
	if (!ReadCell(Key, Data)) return;
	if (const auto* Pending = TempSaveDatas.Find(Old))
	{
		for (const auto& Id : Pending->DestroyedActors) Data.DestroyedActors.AddUnique(Id);
		TempSaveDatas.Remove(Old);
		DirtyCells.Remove(Old);
		DirtyCells.Add(Key);
	}
	auto& Cache = TempSaveDatas.Add(Key, Data);
	Cache.RuntimeActorsSaveDatas.Reset();
	for (auto Actor : TArray(Level->Actors))
	{
		if (!IsPlacedActor(Actor)) continue;
		FGuid Id;
		if (FLibrary::IsSaveInterfaceObject(Actor, Id)) PlacedActors.Add(Id, Actor);
	}
	RestoreRuntimeActors(Level, Data);
	RestorePersistentActors(Level, Data);
	ResolveDeferredReferences();
	if (auto* Current = TempSaveDatas.Find(Key)) Current->RuntimeActorsSaveDatas = MoveTemp(Data.RuntimeActorsSaveDatas);
}

void UStreamingLevelSaveSubsystem::AddDestroyedLevelActor(const FStreamingLevelActorData Info)
{
	if (!HasAuthority() || !Info.IsValid() || !FLibrary::IsSafePathSegment(Info.LevelName)) return;
	FString Key = Info.LevelName;
	for (const auto& Pair : LegacyFiles) if (Pair.Value == Key) { Key = Pair.Key; break; }
	if (!TempSaveDatas.Contains(Key))
	{
		FStreamingLevelSaveData Data;
		if (!ReadCell(Key, Data)) return;
		TempSaveDatas.Add(Key, MoveTemp(Data));
	}
	TempSaveDatas.FindChecked(Key).DestroyedActors.AddUnique(Info.ActorGuid);
	DirtyCells.Add(Key);
}

void UStreamingLevelSaveSubsystem::OnLevelActorDestroyed(AActor* Actor)
{
	if (!Actor || !AcceptWorld(Actor->GetWorld())) return;
	PendingRestore.Remove(Actor);
	if (const FGuid* Id = ActorIds.Find(Actor)) LiveActors.Remove(*Id);
	ActorIds.Remove(Actor);
	Locations.Remove(Actor);
	if (!IsPlacedActor(Actor) || Actor->GetWorld() == OutgoingWorld.Get() || IsIgnored(Actor->GetLevel())) return;
	FStreamingLevelActorData Info;
	if (FLibrary::GetLevelActorData(Actor, Info))
	{
		LegacyFiles.FindOrAdd(Info.LevelName) = FLibrary::GetLevelName(Actor->GetLevel()->GetOutermost()->GetName());
		PlacedActors.Remove(Info.ActorGuid);
		AddDestroyedLevelActor(Info);
	}
}

void UStreamingLevelSaveSubsystem::BeforeWorldBegins(UWorld* World)
{
	if (World) StartLevel(World->PersistentLevel, World);
}

void UStreamingLevelSaveSubsystem::BeforeLevelVisible(UWorld* World, const ULevelStreaming*, ULevel* Level)
{
	if (!AcceptWorld(World) || IsIgnored(Level) || World == OutgoingWorld.Get()) return;
	ActivateSession(World);
	const FString Key = FLibrary::GetLevelName(Level);
	LegacyFiles.Add(Key, FLibrary::GetLevelName(Level->GetOutermost()->GetName()));
	FStreamingLevelSaveData Data;
	if (!ReadCell(Key, Data)) return;
	TempSaveDatas.Add(Key, Data);
	const TSet<FGuid> Destroyed(Data.DestroyedActors);
	if (Destroyed.IsEmpty() && Data.SaveDatas.IsEmpty()) return;
	for (auto Actor : TArray(Level->Actors))
	{
		FGuid Id;
		if (!IsPlacedActor(Actor) || !FLibrary::IsSaveInterfaceObject(Actor, Id)) continue;
		bool bDestroyed = Destroyed.Contains(Id);
		if (!bDestroyed && !Destroyed.IsEmpty())
			for (const auto& Old : LegacyIds(Actor)) bDestroyed |= Destroyed.Contains(Old);
		if (bDestroyed) Actor->Destroy(true);
		else if (const auto* Value = FindData(Actor, Id, Data.SaveDatas)) FInterface::Execute_PrepareForStreamingRestore(Actor, *Value);
	}
}
