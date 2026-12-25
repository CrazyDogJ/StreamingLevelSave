#include "StreamingLevelSaveSubsystem.h"
#include "StreamingLevelSaveFiles.h"
#include "StreamingLevelSaveLibrary.h"
#include "StreamingLevelSaveSequence.h"
#include "StreamingLevelSaveSettings.h"
#include "ImageUtils.h"
#include "Engine/GameViewportClient.h"
#include "HAL/PlatformFileManager.h"
#include "StreamingLevelSaveWorldSubsystem.h"

using FLibrary = UStreamingLevelSaveLibrary;

namespace
{
	IPlatformFile& Files() { return FPlatformFileManager::Get().GetPlatformFile(); }
	FString SaveRoot() { return FPaths::ProjectSavedDir() / TEXT("SaveGames"); }
	FString NewSession() { return FLibrary::GetTempFileFolder() / FGuid::NewGuid().ToString(); }
	TSet<FString> BusySlots;
}

bool UStreamingLevelSaveSubsystem::HasAuthority() const
{
	const UWorld* World = GetWorld();
	return UStreamingLevelSaveSettings::GetEnableSaveLoad() && World && World->IsGameWorld() && World->GetNetMode() != NM_Client;
}

const ULevel* UStreamingLevelSaveSubsystem::GetRuntimeLevel(const AActor* Actor) const
{
	auto* Registry = IsValid(Actor) ? UWorld::GetSubsystem<UStreamingLevelSaveWorldSubsystem>(Actor->GetWorld()) : nullptr;
	return Registry ? Registry->GetRuntimeLevel(Actor) : nullptr;
}

FGuid UStreamingLevelSaveSubsystem::GetSavedActorId(AActor* Actor) const
{
	auto* Registry = UWorld::GetSubsystem<UStreamingLevelSaveWorldSubsystem>(GetWorld());
	return Registry ? Registry->GetSavedActorId(Actor) : FGuid();
}

AActor* UStreamingLevelSaveSubsystem::FindSavedActor(FGuid Id) const
{
	auto* Registry = UWorld::GetSubsystem<UStreamingLevelSaveWorldSubsystem>(GetWorld());
	return Registry ? Registry->FindSavedActor(Id) : nullptr;
}

void UStreamingLevelSaveSubsystem::AddDestroyedLevelActor(const FStreamingLevelActorData Info)
{
	if (!HasAuthority() || !Info.IsValid() || Info.LevelName != FLibrary::GetWorldKey(GetWorld())) return;
	if (auto* Registry = GetWorld()->GetSubsystem<UStreamingLevelSaveWorldSubsystem>(); Registry && Registry->Ready())
		Registry->MarkDestroyed(Info.ActorGuid);
}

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
				auto* Registry = GetWorld()->GetSubsystem<UStreamingLevelSaveWorldSubsystem>();
				bSuccess = Registry && Registry->ReloadInPlace();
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

bool UStreamingLevelSaveSubsystem::ReadCell(const FString& Key, FStreamingLevelSaveData& Out)
{
	if (DamagedCells.Contains(Key)) return false;
	const FString Path = SessionDirectory / (Key + TEXT(".sav"));
	if (StreamingSaveFiles::Recover(Path, false) && (!Files().FileExists(*Path) || StreamingSaveFiles::ReadCell(Path, Out))) return true;
	DamagedCells.Add(Key);
	UE_LOG(LogTemp, Error, TEXT("StreamingLevelSave: refusing to overwrite unreadable record %s"), *Path);
	return false;
}

bool UStreamingLevelSaveSubsystem::WriteCell(const FString& Key, FStreamingLevelSaveData& Data)
{
	if (DamagedCells.Contains(Key)) return false;
	const FString Path = SessionDirectory / (Key + TEXT(".sav"));
	const bool bEmpty = Data.RuntimeActorsSaveDatas.IsEmpty() && Data.DestroyedActors.IsEmpty() && Data.SaveDatas.IsEmpty();
	if (bEmpty ? (!Files().FileExists(*Path) || Files().DeleteFile(*Path)) :
		(Files().CreateDirectoryTree(*SessionDirectory) && StreamingSaveFiles::WriteCell(Path, Data)))
	{
		FailedCaptures.Remove(Key);
		return true;
	}
	UE_LOG(LogTemp, Error, TEXT("StreamingLevelSave: could not commit %s"), *Path);
	FailedCaptures.Add(Key);
	return false;
}

bool UStreamingLevelSaveSubsystem::CollectCells()
{
	if (!HasAuthority() || bCollecting || !DamagedCells.IsEmpty() || !Files().CreateDirectoryTree(*SessionDirectory)) return false;
	TGuardValue<bool> Collecting(bCollecting, true);
	auto* Registry = GetWorld()->GetSubsystem<UStreamingLevelSaveWorldSubsystem>();
	return Registry && Registry->Capture(nullptr) && FailedCaptures.IsEmpty();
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
	FCoreUObjectDelegates::PostLoadMapWithWorld.AddUObject(this, &ThisClass::PostLoadMapWithWorld);
	const auto Class = UStreamingLevelSaveSettings::GetDefaultSaveSequenceClass();
	if (Class && !Class->HasAnyClassFlags(CLASS_Abstract))
	{
		SaveLoadSequence = NewObject<UStreamingLevelSaveSequence>(this, Class);
		SaveLoadSequence->SetSubsystem(this);
	}
}

void UStreamingLevelSaveSubsystem::ClearSessionDirectory()
{
	if (!SessionDirectory.IsEmpty() && Files().DirectoryExists(*SessionDirectory) && !Files().DeleteDirectoryRecursively(*SessionDirectory))
		UE_LOG(LogTemp, Warning, TEXT("StreamingLevelSave: could not remove session directory %s"), *SessionDirectory);
}

void UStreamingLevelSaveSubsystem::ClearAllTempFiles()
{
	if (!HasAuthority() || bCollecting) return;
	auto* Registry = GetWorld()->GetSubsystem<UStreamingLevelSaveWorldSubsystem>();
	if (Registry && Registry->bCapturing) return;
	if (Registry) Registry->ResetProgress();
	ClearSessionDirectory();
	SessionDirectory = NewSession();
	DamagedCells.Reset();
	FailedCaptures.Reset();
}

void UStreamingLevelSaveSubsystem::Deinitialize()
{
	bEndingSequence = true;
	FCoreUObjectDelegates::PostLoadMapWithWorld.RemoveAll(this);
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
	if (UStreamingLevelSaveSettings::GetClearTempFilesOnEndGame() && FailedCaptures.IsEmpty()) ClearSessionDirectory();
	Super::Deinitialize();
}

void UStreamingLevelSaveSubsystem::ActivateSession(UWorld* World)
{
	if (PreparedSession.IsEmpty() || OutgoingWorld.Get() == World) return;
	ClearSessionDirectory();
	DamagedCells.Reset();
	FailedCaptures.Reset();
	LoadedSlotWorld = World;
	SessionDirectory = MoveTemp(PreparedSession);
	PreparedSession.Reset();
	OutgoingWorld.Reset();
}

void UStreamingLevelSaveSubsystem::PostLoadMapWithWorld(UWorld* World)
{
	if (!World || World != GetWorld() || !HasAuthority()) return;
	ActivateSession(World);
	if (LoadedSlotWorld.Get() != World && GetDefault<UStreamingLevelSaveSettings>()->PostLoadMapClearTemp.Contains(FLibrary::GetLevelName(World->GetOutermost()->GetName())))
		ClearAllTempFiles();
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
