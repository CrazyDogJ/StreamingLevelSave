#include "StreamingLevelSaveWorldSubsystem.h"
#include "StreamingLevelSaveSubsystem.h"
#include "StreamingLevelSaveLibrary.h"
#include "StreamingLevelSaveSettings.h"
#include "StreamingLevelSaveFiles.h"
#include "Streaming/LevelStreamingDelegates.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/ActorInstanceGuids.h"
#include "WorldPartition/WorldPartitionRuntimeCell.h"
#include "WorldPartition/RuntimeHashSet/WorldPartitionRuntimeCellDataHashSet.h"
#include "TimerManager.h"

using FLibrary = UStreamingLevelSaveLibrary;
using FRegistry = UStreamingLevelSaveWorldSubsystem;

bool FRegistry::ShouldCreateSubsystem(UObject* Outer) const
{
	const UWorld* World = Cast<UWorld>(Outer);
	return Super::ShouldCreateSubsystem(Outer) && World && World->IsGameWorld() &&
		World->GetNetMode() != NM_Client && UStreamingLevelSaveSettings::GetEnableSaveLoad();
}

void FRegistry::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	FCoreUObjectDelegates::GetPostGarbageCollect().AddUObject(this, &ThisClass::PruneSnapshots);
	GetWorld()->OnWorldPreBeginPlay.AddUObject(this, &ThisClass::BeforeWorldBegins);
	DestructionHandler = GetWorld()->AddOnActorDestroyedHandler(FOnActorDestroyed::FDelegate::CreateUObject(this, &ThisClass::ActorDestroyed));
	FLevelStreamingDelegates::OnLevelBeginMakingVisible.AddUObject(this, &ThisClass::BeforeVisible);
	FWorldDelegates::LevelAddedToWorld.AddUObject(this, &ThisClass::StartLevel);
	FWorldDelegates::PreLevelRemovedFromWorld.AddUObject(this, &ThisClass::RemoveLevel);
}

FGuid FRegistry::InstanceGuid(const AActor* Actor)
{
	if (const auto* Id = InstanceGuids.Find(Actor)) return *Id;
	const FGuid Id = FActorInstanceGuid::GetActorInstanceGuid(*Actor);
	if (Id.IsValid()) InstanceGuids.Add(Actor, Id);
	return Id;
}

void FRegistry::PostInitialize()
{
	Super::PostInitialize();
	// Cooked builds discard the annotation in AActor::PostRegisterAllComponents.
	// The persistent level does not receive OnLevelBeginMakingVisible.
	for (const AActor* Actor : GetWorld()->PersistentLevel->Actors)
		if (IsPlacedActor(Actor)) InstanceGuid(Actor);
}

void FRegistry::Deinitialize()
{
	FCoreUObjectDelegates::GetPostGarbageCollect().RemoveAll(this);
	FLevelStreamingDelegates::OnLevelBeginMakingVisible.RemoveAll(this);
	FWorldDelegates::LevelAddedToWorld.RemoveAll(this);
	FWorldDelegates::PreLevelRemovedFromWorld.RemoveAll(this);
	GetWorld()->OnWorldPreBeginPlay.RemoveAll(this);
	GetWorld()->RemoveOnActorDestroyedHandler(DestructionHandler);
	GetWorld()->GetTimerManager().ClearTimer(RecoveryTimer);
	Visible.Reset();
	Super::Deinitialize();
}

UStreamingLevelSaveSubsystem* FRegistry::Session() const
{
	return UGameInstance::GetSubsystem<UStreamingLevelSaveSubsystem>(GetWorld()->GetGameInstance());
}

bool FRegistry::Ready()
{
	auto* Store = Session();
	if (!Store || bLeaving || bResetting || GetWorld()->GetNetMode() == NM_Client || Store->OutgoingWorld.Get() == GetWorld()) return false;
	if (!bInitializedStore)
	{
		Store->ActivateSession(GetWorld());
		WorldKey = FLibrary::GetWorldKey(GetWorld());
		bInitializedStore = Store->ReadCell(WorldKey, Placed);
	}
	return bInitializedStore;
}

bool FRegistry::Accepts(const ULevel* Level) const
{
	if (!IsValid(Level) || Level->GetWorld() != GetWorld()) return false;
	const auto* Cell = Cast<UWorldPartitionRuntimeCell>(Level->GetWorldPartitionRuntimeCell());
	const auto& Ignore = GetDefault<UStreamingLevelSaveSettings>()->IgnoreLevelNames;
	return !(Cell && Cell->GetIsHLOD()) && !Ignore.Contains(FLibrary::GetLevelName(Level->GetOutermost()->GetName()));
}

void FRegistry::BeforeWorldBegins()
{
	for (ULevel* Level : GetWorld()->GetLevels())
		if (Level && Level->bIsVisible) StartLevel(Level, GetWorld());
}

void FRegistry::BeforeVisible(UWorld* World, const ULevelStreaming*, ULevel* Level)
{
	if (World == GetWorld() && Accepts(Level) && Ready()) PreparePlaced(Level);
}

void FRegistry::StartLevel(ULevel* Level, UWorld* World)
{
	if (World != GetWorld() || !Accepts(Level) || Visible.Contains(Level) || !Ready()) return;
	const FString Key = FLibrary::GetLevelName(Level);
	FStreamingLevelSaveData Data;
	if (!Session()->ReadCell(Key, Data)) return;
	Visible.Add(Level);
	if (const auto* Cell = Cast<UWorldPartitionRuntimeCell>(Level->GetWorldPartitionRuntimeCell()); Cell && Cell->IsSpatiallyLoaded())
	{
		auto& Entry = SpatialCells.FindOrAdd(Level);
		Entry.Key = Key;
		Entry.Layers = Cell->GetDataLayers();
		Entry.Bounds = Cell->GetCellBounds();
		Entry.ContentBounds = Cell->GetContentBounds().IsValid ? Cell->GetContentBounds() : Entry.Bounds;
		if (auto* Hash = Cast<UWorldPartitionRuntimeCellDataHashSet>(Cell->RuntimeCellData)) Entry.bIs2D = Hash->bIs2D;
		Entry.Grid = Cell->RuntimeCellData->GridName;
		if (const auto* Partition = Cell->GetOuterWorld() ? Cell->GetOuterWorld()->GetWorldPartition() : nullptr) Entry.Transform = Partition->GetInstanceTransform();
		++Revision;
		bBoundsDirty = true;
	}
	PreparePlaced(Level);
	RestorePlaced(Level);
	RestoreRuntimeActors(Level, Data);
	if (auto* Cache = Visible.Find(Level)) *Cache = MoveTemp(Data); // only unresolved spawns
	ResolveDeferredReferences();
}

void FRegistry::MarkDestroyed(FGuid Id)
{
	Placed.DestroyedActors.Add(Id);
	Placed.SaveDatas.Remove(Id);
}

void FRegistry::ActorDestroyed(AActor* Actor)
{
	Recovery.Remove(Actor);
	PendingRestore.Remove(Actor);
	FGuid Id;
	if (ActorIds.RemoveAndCopyValue(Actor, Id)) LiveActors.Remove(Id);
	Locations.Remove(Actor);
	if (!PlacedIds.RemoveAndCopyValue(Actor, Id)) return;
	PlacedActors.Remove(Id);
	if (!bLeaving && !bResetting && !GetWorld()->bIsTearingDown && Prepared.Contains(Actor->GetLevel()) && Ready())
		MarkDestroyed(Id);
}

bool FRegistry::Capture(const ULevel* Removing)
{
	if (!Ready() || bCapturing) return false;
	TGuardValue<bool> Guard(bCapturing, true);
	FGroups Groups;
	RefreshAssignments(Groups, Removing);
	// UE destroys actors outered to a departing level even if they moved into
	// another cell. Respawn just those actors under the persistent level.
	if (Removing)
	{
		TMap<const ULevel*, FStreamingLevelSaveData> Transfers;
		for (const auto& Pair : Groups)
		{
			auto* Marker = Pair.Value.Marker;
			if (Pair.Key == Removing || !Visible.Contains(Pair.Key) || !IsValid(Marker) || !Marker->bSave) continue;
			AActor* Actor = Marker->GetOwner();
			if (IsValid(Actor) && Actor->GetLevel() == Removing &&
				!StoreRuntimeActor(Marker, Transfers.FindOrAdd(Pair.Key).RuntimeActorsSaveDatas.AddDefaulted_GetRef())) return false;
		}
		for (auto& Pair : Transfers)
		{
			for (const auto& Entry : Pair.Value.RuntimeActorsSaveDatas)
				if (auto* Old = FindSavedActor(Entry.InstanceId)) Old->Destroy(true);
			RestoreRuntimeActors(Pair.Key, Pair.Value);
			Visible.FindChecked(Pair.Key).RuntimeActorsSaveDatas.Append(MoveTemp(Pair.Value.RuntimeActorsSaveDatas));
		}
		if (!Transfers.IsEmpty()) ResolveDeferredReferences();
	}
	bool bOk = true;
	TArray<const ULevel*> Levels;
	Visible.GenerateKeyArray(Levels);
	for (const ULevel* Level : Levels)
	{
		if (!IsValid(Level) || !Visible.Contains(Level) || (Removing && Level != Removing)) continue;
		if (!SavePlaced(Level)) return false;
		FStreamingLevelSaveData Data = Visible.FindChecked(Level);
		TArray<TWeakObjectPtr<AActor>> Captured;
		for (auto It = Groups.CreateConstKeyIterator(Level); It; ++It)
		{
			auto* Marker = It.Value().Marker;
			if (!IsValid(Marker) || !IsValid(Marker->GetOwner()) || !Marker->bSave) continue;
			AActor* Actor = Marker->GetOwner();
			FStreamingLevelSaveRuntimeData Entry;
			if (!StoreRuntimeActor(Marker, Entry)) return false;
			if (It.Value().bUseCheckpoint)
			{
				const auto* Point = Entry.PhysicsCheckpoint.GetPtr<FStreamingPhysicsCheckpoint>();
				if (!Point) return false;
				Entry.ActorTransform = Point->Transform;
				Entry.ActorVelocity = Entry.AngularVelocity = FVector::ZeroVector;
			}
			Data.RuntimeActorsSaveDatas.Add(MoveTemp(Entry));
			Captured.Add(Actor);
		}
		if (!Session()->WriteCell(FLibrary::GetLevelName(Level), Data)) bOk = false;
		else if (Removing)
			for (const auto& Actor : Captured) if (Actor.IsValid()) Actor->Destroy(true);
	}
	// A streaming unload only changes the in-memory GUID table. Flush it once per save or travel.
	if (!Removing) bOk &= Session()->WriteCell(WorldKey, Placed);
	return bOk;
}

void FRegistry::RemoveLevel(ULevel* Level, UWorld* World)
{
	if (World != GetWorld() || bLeaving) return;
	if (!Level)
	{
		if (Ready() && !Capture(nullptr)) Session()->DamagedCells.Add(WorldKey);
		bLeaving = true;
		return;
	}
	if (Visible.Contains(Level) && Ready() && !Capture(Level)) Session()->DamagedCells.Add(FLibrary::GetLevelName(Level));
	if (const auto* Participants = Prepared.Find(Level))
	{
		for (const auto& Actor : *Participants)
		{
			FGuid Id;
			if (PlacedIds.RemoveAndCopyValue(Actor, Id)) PlacedActors.Remove(Id);
		}
	}
	Prepared.Remove(Level);
	Visible.Remove(Level);
	SpatialCells.Remove(Level);
	++Revision;
	bBoundsDirty = true;
}

void FRegistry::ResetProgress()
{
	Placed = {};
	DeferredReferences.Reset();
	for (auto& Pair : Visible) Pair.Value = {};
}

bool FRegistry::ReloadInPlace()
{
	auto* Store = Session();
	if (!Store || bCapturing) return false;
	FStreamingLevelSaveData Incoming;
	const FString Path = Store->PreparedSession / (WorldKey + TEXT(".sav"));
	if (IFileManager::Get().FileExists(*Path) && !StreamingSaveFiles::ReadCell(Path, Incoming)) return false;
	// Recreating an already destroyed map actor requires a fresh map.
	for (FGuid Id : Placed.DestroyedActors) if (!Incoming.DestroyedActors.Contains(Id)) return false;
	TArray<const ULevel*> Levels;
	Visible.GenerateKeyArray(Levels);
	{
		TGuardValue<bool> Resetting(bResetting, true);
		TArray<TWeakObjectPtr<AActor>> Old;
		LiveActors.GenerateValueArray(Old);
		for (auto& Actor : Old) if (Actor.IsValid()) Actor->Destroy(true);
		RestoreDefaults();
		ResetProgress();
		Visible.Reset();
		Prepared.Reset();
		PlacedActors.Reset();
		PlacedIds.Reset();
		Store->OutgoingWorld.Reset();
		Store->ActivateSession(GetWorld());
		Placed = MoveTemp(Incoming);
	}
	for (const ULevel* Level : Levels) StartLevel(const_cast<ULevel*>(Level), GetWorld());
	return Store->DamagedCells.IsEmpty();
}
