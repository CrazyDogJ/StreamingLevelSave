#include "StreamingLevelSaveSubsystem.h"
#include "StreamingLevelSaveFiles.h"
#include "StreamingLevelSaveLibrary.h"
#include "StreamingLevelSaveSequence.h"
#include "StreamingLevelSaveSettings.h"
#include "ImageUtils.h"
#include "Engine/GameViewportClient.h"
#include "HAL/PlatformFileManager.h"
#include "Streaming/LevelStreamingDelegates.h"
#include "WorldPartition/WorldPartitionRuntimeCell.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/RuntimeHashSet/WorldPartitionRuntimeCellDataHashSet.h"

using FLibrary = UStreamingLevelSaveLibrary;

namespace
{
	IPlatformFile& Files() { return FPlatformFileManager::Get().GetPlatformFile(); }
	FString SaveRoot() { return FPaths::ProjectSavedDir() / TEXT("SaveGames"); }
	FString NewSession() { return FLibrary::GetTempFileFolder() / FGuid::NewGuid().ToString(); }
	TSet<FString> BusySlots;
}

FStreamingLevelSaveData* UStreamingLevelSaveSubsystem::GetOrAddCellSaveData(const FString& Name, TMap<FString, FStreamingLevelSaveData>& Map)
{
	return FLibrary::IsSafePathSegment(Name) ? &Map.FindOrAdd(Name) : nullptr;
}

FStreamingLevelSaveData* UStreamingLevelSaveSubsystem::GetOrAddTempCellSaveData(const FString& Name)
{
	return GetOrAddCellSaveData(Name, TempSaveDatas);
}

bool UStreamingLevelSaveSubsystem::AcceptWorld(const UWorld* World) const
{
	return UStreamingLevelSaveSettings::GetEnableSaveLoad() && World && World->IsGameWorld() &&
		World->GetGameInstance() == GetGameInstance() && World->GetNetMode() != NM_Client;
}

bool UStreamingLevelSaveSubsystem::HasAuthority() const { return AcceptWorld(GetWorld()); }
bool UStreamingLevelSaveSubsystem::IsSaving() const { return SaveLoadSequence && SaveLoadSequence->bProgressing && SaveLoadSequence->bSaving; }
bool UStreamingLevelSaveSubsystem::IsLoading() const { return SaveLoadSequence && SaveLoadSequence->bProgressing && !SaveLoadSequence->bSaving; }
bool UStreamingLevelSaveSubsystem::IsAllowSaving() const
{
	return HasAuthority() && SaveLoadSequence && !SaveLoadSequence->bProgressing && SaveLoadSequence->IsAllowSaving();
}

void UStreamingLevelSaveSubsystem::SetSlotIfValid(const FString& Slot)
{
	if (HasAuthority() && OperationSlot.IsEmpty() && FLibrary::IsSafePathSegment(Slot)) CurrentSaveGameSlot = Slot;
}

FString UStreamingLevelSaveSubsystem::ResolveSlotFile(const FString& RelativeName) const
{
	return StreamingSaveFiles::SlotFile(IsSaving() ? StagingSlot : CurrentSaveGameSlot, RelativeName);
}

void UStreamingLevelSaveSubsystem::BeginSaveLoadSequence(FString Slot, bool bSaving, bool bMultiplay, bool bLan)
{
	if (!HasAuthority() || !SaveLoadSequence || !OperationSlot.IsEmpty() || bEndingSequence || !PreparedSession.IsEmpty()) return;
	if (!FLibrary::IsSafePathSegment(Slot) || !FLibrary::IsSafePathSegment(SaveLoadSequence->LevelsSaveFolder) || BusySlots.Contains(Slot.ToLower()))
	{
		OnSaveLoadFailed.Broadcast();
		return;
	}
	OperationSlot = Slot;
	BusySlots.Add(Slot.ToLower());
	PreviousSlot = CurrentSaveGameSlot;
	const FString Folder = FLibrary::MakeSaveGameFolder(Slot);
	if (!Files().CreateDirectoryTree(*SaveRoot())) { FailSequence(); return; }
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX
	SlotLock = MakeUnique<FSystemWideCriticalSection>(TEXT("StreamingLevelSave-") + FGuid::NewDeterministicGuid(FPaths::ConvertRelativePathToFull(Folder).ToLower()).ToString());
	if (!SlotLock->IsValid()) { FailSequence(); return; }
#endif
	if (!StreamingSaveFiles::Recover(Folder, true) || (bSaving && !SaveLoadSequence->IsAllowSaving()))
	{
		FailSequence();
		return;
	}

	// A late latent callback retains its original sequence and cannot finish its successor.
	auto* Previous = SaveLoadSequence;
	SaveLoadSequence = NewObject<UStreamingLevelSaveSequence>(this, Previous->GetClass());
	SaveLoadSequence->LevelsSaveFolder = Previous->LevelsSaveFolder;
	Previous->SetSubsystem(nullptr);
	auto* Sequence = SaveLoadSequence;
	Sequence->SetSubsystem(this);
	Sequence->SaveFileName = Slot;
	Sequence->bSaving = bSaving;
	Sequence->bMultiplay = bMultiplay;
	Sequence->bLan = bLan;
	Sequence->bProgressing = true;
	bPreparedForCompletion = false;
	OperationLevels = Sequence->LevelsSaveFolder;
	CurrentSaveGameSlot = Slot;

	if (bSaving)
	{
		StagingSlot = TEXT(".sls-stage-") + FGuid::NewGuid().ToString();
		const FString Stage = SaveRoot() / StagingSlot;
		if (!Files().CreateDirectoryTree(*Stage) ||
			(Files().DirectoryExists(*Folder) && !Files().CopyDirectoryTree(*Stage, *Folder, true)))
		{ EndSaveLoadSequence(false); return; }
		OnPreSave.Broadcast();
		if (SaveLoadSequence != Sequence || !Sequence->bProgressing) return;
		const FString Levels = Stage / OperationLevels;
		if ((Files().DirectoryExists(*Levels) && !Files().DeleteDirectoryRecursively(*Levels)) ||
			!CollectCells() || !StreamingSaveFiles::CopyCells(SessionDirectory, Levels, false))
		{ EndSaveLoadSequence(false); return; }
		bPreparedForCompletion = true;
		Sequence->BeginSave();
	}
	else
	{
		const bool bValid = Sequence->CheckSaveFileNameValid(Slot);
		if (SaveLoadSequence != Sequence || !Sequence->bProgressing) return;
		if (!bValid) { EndSaveLoadSequence(false); return; }
		PreparedSession = NewSession();
		if (!StreamingSaveFiles::CopyCells(Folder / OperationLevels, PreparedSession, true))
		{ EndSaveLoadSequence(false); return; }
		bPreparedForCompletion = true;
		OutgoingWorld = GetWorld();
		OnPreLoad.Broadcast();
		if (SaveLoadSequence == Sequence && Sequence->bProgressing) Sequence->BeginLoad();
	}
}

void UStreamingLevelSaveSubsystem::FailSequence()
{
	UE_LOG(LogTemp, Error, TEXT("StreamingLevelSave: operation failed for slot '%s'"), *OperationSlot);
	BusySlots.Remove(OperationSlot.ToLower());
	OperationSlot.Reset();
	SlotLock.Reset();
	OnSaveLoadFailed.Broadcast();
}

void UStreamingLevelSaveSubsystem::EndSaveLoadSequence(bool bSuccess)
{
	if (!SaveLoadSequence || !SaveLoadSequence->bProgressing || bEndingSequence) return;
	const bool bSave = IsSaving();
	bSuccess &= bPreparedForCompletion;
	{
		TGuardValue<bool> Ending(bEndingSequence, true);
		if (bSave && bSuccess)
			bSuccess = !StagingSlot.IsEmpty() && StreamingSaveFiles::Replace(FLibrary::MakeSaveGameFolder(OperationSlot), SaveRoot() / StagingSlot, true);
		if (!PreparedSession.IsEmpty() && !bSave && bSuccess && GetWorld() == OutgoingWorld.Get())
		{
			const auto* Context = GetGameInstance()->GetWorldContext();
			if (Context && Context->TravelURL.IsEmpty() && GetWorld()->NextURL.IsEmpty() && !GetWorld()->IsInSeamlessTravel())
			{
				// In-place loads can replace runtime actors. A placed actor already destroyed
				// by gameplay requires map travel to be constructed again.
				for (const ULevel* Level : VisibleStreamingLevels)
				{
					const FString Key = FLibrary::GetLevelName(Level);
					const auto* Current = TempSaveDatas.Find(Key);
					if (!Current || Current->DestroyedActors.IsEmpty()) continue;
					FStreamingLevelSaveData Incoming;
					FString Path = PreparedSession / (Key + TEXT(".sav"));
					if (!Files().FileExists(*Path)) Path = PreparedSession / (FLibrary::GetLevelName(Level->GetOutermost()->GetName()) + TEXT(".sav"));
					if (Files().FileExists(*Path) && !StreamingSaveFiles::ReadCell(Path, Incoming)) { bSuccess = false; break; }
					const TSet<FGuid> IncomingDestroyed(Incoming.DestroyedActors);
					if (Current->DestroyedActors.ContainsByPredicate([&](const FGuid& Id){ return !IncomingDestroyed.Contains(Id); }))
					{
						UE_LOG(LogTemp, Warning, TEXT("StreamingLevelSave: reload the map to restore previously destroyed placed actors"));
						bSuccess = false;
						break;
					}
				}
				if (bSuccess)
				{
					TArray<TWeakObjectPtr<AActor>> OldActors;
					LiveActors.GenerateValueArray(OldActors);
					for (const auto& Actor : OldActors) if (Actor.IsValid()) Actor->Destroy(true);
					OutgoingWorld.Reset();
					ActivateSession(GetWorld());
					for (const auto* Level : VisibleStreamingLevels.Array())
						if (IsValid(Level)) LoadLevelInternal(Level);
				}
			}
		}
		SaveLoadSequence->bProgressing = false;
		SaveLoadSequence->CleanUp();
		if (!StagingSlot.IsEmpty()) Files().DeleteDirectoryRecursively(*(SaveRoot() / StagingSlot));
		StagingSlot.Reset();
		if (!bSuccess)
		{
			if (bSave || !PreparedSession.IsEmpty() || !bPreparedForCompletion) CurrentSaveGameSlot = PreviousSlot;
			if (!PreparedSession.IsEmpty()) Files().DeleteDirectoryRecursively(*PreparedSession);
			PreparedSession.Reset();
			OutgoingWorld.Reset();
		}
		BusySlots.Remove(OperationSlot.ToLower());
		OperationSlot.Reset();
		SlotLock.Reset();
	}
	if (!bSuccess) OnSaveLoadFailed.Broadcast();
	else if (bSave) OnSaveComplete.Broadcast();
	else OnLoadComplete.Broadcast();
}

void UStreamingLevelSaveSubsystem::ClearStagedGameplayFiles()
{
	if (!HasAuthority() || !IsSaving() || StagingSlot.IsEmpty()) return;
	const FString Stage = SaveRoot() / StagingSlot;
	TArray<FString> Entries;
	IFileManager::Get().FindFiles(Entries, *(Stage / TEXT("*")), true, true);
	for (const FString& Name : Entries)
	{
		if (Name.Equals(OperationLevels, ESearchCase::IgnoreCase)) continue;
		const FString Path = Stage / Name;
		const bool bOk = Files().DirectoryExists(*Path) ? Files().DeleteDirectoryRecursively(*Path) : Files().DeleteFile(*Path);
		if (!bOk) { EndSaveLoadSequence(false); return; }
	}
}

bool UStreamingLevelSaveSubsystem::IsIgnored(const ULevel* Level) const
{
	if (!IsValid(Level)) return true;
	const auto& Names = GetDefault<UStreamingLevelSaveSettings>()->IgnoreLevelNames;
	return Names.Contains(FLibrary::GetLevelName(Level->GetOutermost()->GetName())) || Names.Contains(FLibrary::GetLevelName(Level));
}

bool UStreamingLevelSaveSubsystem::ReadCell(const FString& Key, FStreamingLevelSaveData& Out)
{
	if (DamagedCells.Contains(Key)) return false;
	if (const auto* Cached = TempSaveDatas.Find(Key)) { Out = *Cached; return true; }
	FString Name = Key;
	const FString Path = SessionDirectory / (Key + TEXT(".sav"));
	if (!StreamingSaveFiles::Recover(Path, false)) { DamagedCells.Add(Key); return false; }
	if (!Files().FileExists(*Path))
	{
		if (const FString* Old = LegacyFiles.Find(Key)) Name = *Old;
	}
	const FString Source = SessionDirectory / (Name + TEXT(".sav"));
	if (!Files().FileExists(*Source)) return true;
	if (StreamingSaveFiles::ReadCell(Source, Out)) return true;
	DamagedCells.Add(Key);
	UE_LOG(LogTemp, Error, TEXT("StreamingLevelSave: refusing to overwrite unreadable cell %s"), *Source);
	return false;
}

bool UStreamingLevelSaveSubsystem::WriteCell(const FString& Key, FStreamingLevelSaveData& Data)
{
	if (DamagedCells.Contains(Key)) return false;
	if (!StreamingSaveFiles::WriteCell(SessionDirectory / (Key + TEXT(".sav")), Data))
	{
		UE_LOG(LogTemp, Error, TEXT("StreamingLevelSave: could not commit cell %s"), *Key);
		TempSaveDatas.Add(Key, Data);
		DirtyCells.Add(Key);
		return false;
	}
	DirtyCells.Remove(Key);
	if (const FString* Old = LegacyFiles.Find(Key); Old && *Old != Key)
	{
		Files().DeleteFile(*(SessionDirectory / (*Old + TEXT(".sav"))));
		LegacyFiles.Remove(Key);
	}
	return true;
}

bool UStreamingLevelSaveSubsystem::CollectCells()
{
	if (!HasAuthority() || bCollecting || !DamagedCells.IsEmpty() || !Files().CreateDirectoryTree(*SessionDirectory)) return false;
	TGuardValue<bool> Collecting(bCollecting, true);
	TMultiMap<const ULevel*, UStreamingLevelSaveComponent*> Groups;
	RefreshAssignments(Groups);
	for (const ULevel* Level : VisibleStreamingLevels.Array())
		if (VisibleStreamingLevels.Contains(Level) && !SaveLevelInternal(Level, true, Groups)) return false;
	for (const FString& Key : DirtyCells.Array())
	{
		FStreamingLevelSaveData Pending = TempSaveDatas.FindRef(Key);
		// A surviving runtime actor was just captured at its current location.
		Pending.RuntimeActorsSaveDatas.RemoveAll([this](const auto& Entry)
		{ const auto* Live = LiveActors.Find(Entry.InstanceId); return Live && Live->IsValid(); });
		if (!WriteCell(Key, Pending)) return false;
		TempSaveDatas.Remove(Key);
	}
	return FailedCaptures.IsEmpty();
}

TArray<FString> UStreamingLevelSaveSubsystem::CollectTempSaveFiles()
{
	TArray<FString> Names;
	if (CollectCells()) IFileManager::Get().FindFiles(Names, *SessionDirectory, TEXT("sav"));
	return Names;
}

TArray<FString> UStreamingLevelSaveSubsystem::FindMetaDataFiles(FString Name)
{
	TArray<FString> Result, Paths;
	if (!FLibrary::IsSafePathSegment(Name)) return Result;
	const FString Root = SaveRoot() + TEXT("/");
	// A process can exit between the directory renames. Recover that slot before
	// listing metadata, so the player's previous save remains discoverable.
	TArray<FString> Backups;
	IFileManager::Get().FindFiles(Backups, *(Root / TEXT(".sls-prev-*")), false, true);
	for (const auto& Backup : Backups)
	{
		const FString Slot = Backup.Mid(10);
		if (!FLibrary::IsSafePathSegment(Slot) || BusySlots.Contains(Slot.ToLower())) continue;
		const FString Folder = FLibrary::MakeSaveGameFolder(Slot);
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX
		FSystemWideCriticalSection Lock(TEXT("StreamingLevelSave-") + FGuid::NewDeterministicGuid(FPaths::ConvertRelativePathToFull(Folder).ToLower()).ToString());
		if (!Lock.IsValid()) continue;
#endif
		StreamingSaveFiles::Recover(Folder, true);
	}
	IFileManager::Get().FindFilesRecursive(Paths, *Root, *Name, true, false);
	for (FString Path : Paths)
		if (FPaths::MakePathRelativeTo(Path, *Root) && !Path.StartsWith(TEXT(".")))
			Result.Add(FPaths::GetBaseFilename(Path, false));
	return Result;
}

void UStreamingLevelSaveSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	if (!UStreamingLevelSaveSettings::GetEnableSaveLoad()) return;
	SessionDirectory = NewSession();
	AssignDelegates();
	const auto Class = UStreamingLevelSaveSettings::GetDefaultSaveSequenceClass();
	if (Class && !Class->HasAnyClassFlags(CLASS_Abstract))
	{
		SaveLoadSequence = NewObject<UStreamingLevelSaveSequence>(this, Class);
		SaveLoadSequence->SetSubsystem(this);
	}
}

void UStreamingLevelSaveSubsystem::ResetSession()
{
	DeferredReferences.Reset();
	PlacedActors.Reset();
	TempSaveDatas.Reset();
	LegacyFiles.Reset();
	DirtyCells.Reset();
	FailedCaptures.Reset();
	DamagedCells.Reset();
}

void UStreamingLevelSaveSubsystem::ClearSessionDirectory()
{
	if (!SessionDirectory.IsEmpty() && Files().DirectoryExists(*SessionDirectory) && !Files().DeleteDirectoryRecursively(*SessionDirectory))
		UE_LOG(LogTemp, Warning, TEXT("StreamingLevelSave: could not remove session directory %s"), *SessionDirectory);
}

void UStreamingLevelSaveSubsystem::ClearAllTempFiles()
{
	if (!HasAuthority() || bCollecting || !ActiveCaptures.IsEmpty()) return;
	ClearSessionDirectory();
	SessionDirectory = NewSession();
	ResetSession();
}

void UStreamingLevelSaveSubsystem::Deinitialize()
{
	bEndingSequence = true;
	if (!DirtyCells.IsEmpty() && HasAuthority() && !CollectCells())
		UE_LOG(LogTemp, Error, TEXT("StreamingLevelSave: unsaved cells remain at shutdown; keeping %s"), *SessionDirectory);
	RemoveDelegates();
	UGameViewportClient::OnScreenshotCaptured().RemoveAll(this);
	if (SaveLoadSequence)
	{
		if (SaveLoadSequence->bProgressing) SaveLoadSequence->CleanUp();
		SaveLoadSequence->SetSubsystem(nullptr);
		SaveLoadSequence = nullptr;
	}
	if (!StagingSlot.IsEmpty()) Files().DeleteDirectoryRecursively(*(SaveRoot() / StagingSlot));
	if (!PreparedSession.IsEmpty()) Files().DeleteDirectoryRecursively(*PreparedSession);
	BusySlots.Remove(OperationSlot.ToLower());
	SlotLock.Reset();
	if (UStreamingLevelSaveSettings::GetClearTempFilesOnEndGame() && DirtyCells.IsEmpty()) ClearSessionDirectory();
	ResetSession();
	VisibleStreamingLevels.Reset();
	RuntimeActorComponents.Reset();
	Super::Deinitialize();
}

void UStreamingLevelSaveSubsystem::ActivateSession(UWorld* World)
{
	if (PreparedSession.IsEmpty() || OutgoingWorld.Get() == World) return;
	ClearSessionDirectory();
	ResetSession();
	LoadedSlotWorld = World;
	SessionDirectory = MoveTemp(PreparedSession);
	PreparedSession.Reset();
	OutgoingWorld.Reset();
}

void UStreamingLevelSaveSubsystem::AttachWorld(UWorld* World)
{
	if (!AcceptWorld(World) || DestructionHandlers.Contains(World)) return;
	World->OnWorldPreBeginPlay.AddUObject(this, &ThisClass::BeforeWorldBegins, World);
	DestructionHandlers.Add(World, World->AddOnActorDestroyedHandler(FOnActorDestroyed::FDelegate::CreateUObject(this, &ThisClass::OnLevelActorDestroyed)));
}
void UStreamingLevelSaveSubsystem::DetachWorld(UWorld* World)
{
	World->OnWorldPreBeginPlay.RemoveAll(this);
	if (FDelegateHandle* Handle = DestructionHandlers.Find(World)) World->RemoveOnActorDestroyedHandler(*Handle);
	DestructionHandlers.Remove(World);
}
void UStreamingLevelSaveSubsystem::OnWorldInit(UWorld* World, const UWorld::InitializationValues Values) { AttachWorld(World); }
void UStreamingLevelSaveSubsystem::OnWorldCleanup(UWorld* World, bool, bool)
{
	if (!World) return;
	PreLevelRemovedFromWorld(nullptr, World);
	// The engine may already have detached a level or cleared its game instance.
	for (auto It = LevelWorlds.CreateIterator(); It; ++It)
	{
		if (It.Value().Get() != World && It.Value().IsValid()) continue;
		VisibleStreamingLevels.Remove(It.Key());
		SpatialCells.Remove(It.Key());
		It.RemoveCurrent();
		++Revision;
	}
	DetachWorld(World);
}
void UStreamingLevelSaveSubsystem::AssignDelegates()
{
	if (!UStreamingLevelSaveSettings::GetEnableSaveLoad()) return;
	RemoveDelegates();
	FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &ThisClass::PostLoadMapWithWorld);
	FLevelStreamingDelegates::OnLevelBeginMakingVisible.AddUObject(this, &ThisClass::BeforeLevelVisible);
	FWorldDelegates::OnPostWorldInitialization.AddUObject(this, &ThisClass::OnWorldInit);
	FWorldDelegates::OnWorldCleanup.AddUObject(this, &ThisClass::OnWorldCleanup);
	FWorldDelegates::LevelAddedToWorld.AddUObject(this, &ThisClass::LevelAddedToWorld);
	FWorldDelegates::PreLevelRemovedFromWorld.AddUObject(this, &ThisClass::PreLevelRemovedFromWorld);
	AttachWorld(GetWorld());
}

void UStreamingLevelSaveSubsystem::RemoveDelegates()
{
	FCoreUObjectDelegates::PostLoadMapWithWorld.RemoveAll(this);
	FLevelStreamingDelegates::OnLevelBeginMakingVisible.RemoveAll(this);
	FWorldDelegates::OnPostWorldInitialization.RemoveAll(this);
	FWorldDelegates::OnWorldCleanup.RemoveAll(this);
	FWorldDelegates::LevelAddedToWorld.RemoveAll(this);
	FWorldDelegates::PreLevelRemovedFromWorld.RemoveAll(this);
	for (auto& Pair : DestructionHandlers)
		if (auto* World = Pair.Key.Get())
		{
			World->OnWorldPreBeginPlay.RemoveAll(this);
			World->RemoveOnActorDestroyedHandler(Pair.Value);
		}
	DestructionHandlers.Reset();
}

void UStreamingLevelSaveSubsystem::StartLevel(ULevel* Level, UWorld* World)
{
	if (!AcceptWorld(World) || !Level || IsIgnored(Level) || VisibleStreamingLevels.Contains(Level)) return;
	AttachWorld(World);
	ActivateSession(World);
	VisibleStreamingLevels.Add(Level);
	LevelWorlds.Add(Level, World);
	if (const auto* Cell = Cast<UWorldPartitionRuntimeCell>(Level->GetWorldPartitionRuntimeCell()); Cell && Cell->IsSpatiallyLoaded() && !Cell->GetIsHLOD())
	{
		auto& Entry = SpatialCells.FindOrAdd(Level);
		Entry.Key = FLibrary::GetLevelName(Level);
		Entry.Layers = Cell->GetDataLayers();
		Entry.Bounds = Cell->GetCellBounds();
		if (auto* Hash = Cast<UWorldPartitionRuntimeCellDataHashSet>(Cell->RuntimeCellData)) Entry.bIs2D = Hash->bIs2D;
		Entry.Grid = Cell->RuntimeCellData->GridName;
		if (const auto* Partition = Cell->GetOuterWorld() ? Cell->GetOuterWorld()->GetWorldPartition() : nullptr) Entry.Transform = Partition->GetInstanceTransform();
	}
	++Revision;
	LoadLevelInternal(Level);
}

void UStreamingLevelSaveSubsystem::PostLoadMapWithWorld(UWorld* World)
{
	if (!AcceptWorld(World)) return;
	ActivateSession(World);
	if (LoadedSlotWorld.Get() != World && GetDefault<UStreamingLevelSaveSettings>()->PostLoadMapClearTemp.Contains(FLibrary::GetLevelName(World->GetOutermost()->GetName())))
		ClearAllTempFiles();
	StartLevel(World->PersistentLevel, World);
}
void UStreamingLevelSaveSubsystem::LevelAddedToWorld(ULevel* Level, UWorld* World)
{
	if (World && World->PersistentLevel != Level) StartLevel(World->PersistentLevel, World);
	StartLevel(Level, World);
}

void UStreamingLevelSaveSubsystem::RemoveLevels(const TArray<const ULevel*>& Levels, UWorld* World)
{
	TMultiMap<const ULevel*, UStreamingLevelSaveComponent*> Groups;
	const bool bCapture = World != OutgoingWorld.Get();
	if (bCapture)
	{
		RefreshAssignments(Groups);
		// Actors physically spawned into a streaming level are removed by UE even if
		// their logical cell changed. Rehome them before their original level leaves.
		TMap<const ULevel*, TSet<FGuid>> Transfers;
		for (const auto& Pair : Groups)
		{
			const auto* Marker = Pair.Value;
			if (IsValid(Marker) && IsValid(Marker->GetOwner()) && Marker->bSave &&
				Levels.Contains(Marker->GetOwner()->GetLevel()) && !Levels.Contains(Pair.Key) && VisibleStreamingLevels.Contains(Pair.Key))
				Transfers.FindOrAdd(Pair.Key).Add(Marker->InstanceId);
		}
		for (const auto& Pair : Transfers)
		{
			FStreamingLevelSaveData Snapshot;
			if (!SaveLevelInternal(Pair.Key, true, Groups, &Snapshot)) continue;
			Snapshot.RuntimeActorsSaveDatas.RemoveAll([&](const auto& Entry){ return !Pair.Value.Contains(Entry.InstanceId); });
			for (const auto& Entry : Snapshot.RuntimeActorsSaveDatas)
				if (AActor* Previous = FindSavedActor(Entry.InstanceId)) Previous->Destroy(true);
			RestoreRuntimeActors(Pair.Key, Snapshot);
			if (auto* Cache = TempSaveDatas.Find(FLibrary::GetLevelName(Pair.Key)))
				Cache->RuntimeActorsSaveDatas.Append(Snapshot.RuntimeActorsSaveDatas);
		}
	}
	for (const ULevel* Level : Levels)
	{
		if (!VisibleStreamingLevels.Contains(Level) || !IsValid(Level) || Level->GetWorld() != World) continue;
		if (bCapture && !SaveLevelInternal(Level, false, Groups))
		{
			const FString Key = FLibrary::GetLevelName(Level);
			if (!DirtyCells.Contains(Key)) FailedCaptures.Add(Key);
		}
		for (auto It = PlacedActors.CreateIterator(); It; ++It)
			if (!It.Value().IsValid() || It.Value()->GetLevel() == Level) It.RemoveCurrent();
		LevelWorlds.Remove(Level);
		SpatialCells.Remove(Level);
		VisibleStreamingLevels.Remove(Level);
		++Revision;
	}
}

void UStreamingLevelSaveSubsystem::PreLevelRemovedFromWorld(ULevel* Level, UWorld* World)
{
	if (!AcceptWorld(World)) return;
	if (Level) RemoveLevels({Level}, World);
	else RemoveLevels(VisibleStreamingLevels.Array(), World);
}

void UStreamingLevelSaveSubsystem::TakeScreenshot()
{
	if (!GetWorld() || !GetGameInstance() || !GetGameInstance()->GetGameViewportClient() || GetWorld()->GetNetMode() == NM_DedicatedServer)
	{
		ScreenShotCaptured.Broadcast({});
		return;
	}
	UGameViewportClient::OnScreenshotCaptured().RemoveAll(this);
	UGameViewportClient::OnScreenshotCaptured().AddUObject(this, &ThisClass::OnScreenshotCaptured);
	FScreenshotRequest::RequestScreenshot(false);
}

void UStreamingLevelSaveSubsystem::OnScreenshotCaptured(int32 Width, int32 Height, const TArray<FColor>& Colors)
{
	UGameViewportClient::OnScreenshotCaptured().RemoveAll(this);
	FSaveGameScreenshotData Result;
	FImageUtils::ThumbnailCompressImageArray(Width, Height, Colors, Result.Data);
	ScreenShotCaptured.Broadcast(Result);
}
UTexture2D* UStreamingLevelSaveSubsystem::LoadScreenshot(const FSaveGameScreenshotData PngData)
{
	return PngData.Data.IsEmpty() ? nullptr : FImageUtils::ImportBufferAsTexture2D(PngData.Data);
}
