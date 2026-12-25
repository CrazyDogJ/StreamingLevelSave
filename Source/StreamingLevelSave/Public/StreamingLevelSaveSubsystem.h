#pragma once

#include "CoreMinimal.h"
#include "StreamingLevelSaveComponent.h"
#include "StreamingLevelSaveStructs.h"
#include "StreamingLevelSaveInterface.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Engine/World.h"
#include "HAL/CriticalSection.h"
#include "StreamingLevelSaveSubsystem.generated.h"

class UStreamingLevelSaveSequence;
class UStreamingLevelSaveComponent;

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FSaveGameDelegate);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnScreenshotCapturedBlueprint, FSaveGameScreenshotData, Data);

UCLASS()
class STREAMINGLEVELSAVE_API UStreamingLevelSaveSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	/** Resolve before spawn. A null result retains the record for a later retry. */
	static UClass* ResolveRuntimeActorClass(const FStreamingLevelSaveRuntimeData& Data);


	UPROPERTY(BlueprintAssignable)
	FSaveGameDelegate OnPreSave;

	UPROPERTY(BlueprintAssignable)
	FSaveGameDelegate OnSaveComplete;

	UPROPERTY(BlueprintAssignable)
	FSaveGameDelegate OnPreLoad;

	UPROPERTY(BlueprintAssignable)
	FSaveGameDelegate OnLoadComplete;

	// Saving Loading ==========================
	UPROPERTY(BlueprintReadOnly)
	UStreamingLevelSaveSequence* SaveLoadSequence = nullptr;

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save Subsystem")
	void SetCurrentSaveSlotName(FString String)
	{
		SetSlotIfValid(String);
	}

	UFUNCTION(BlueprintPure, Category = "Streaming Level Save Subsystem")
	FString GetCurrentSaveSlotName() const
	{
		return CurrentSaveGameSlot;
	}

	UFUNCTION(BlueprintPure, Category = "Streaming Level Save Subsystem")
	FString GetSaveSlotName(FString SlotName) const
	{
		return ResolveSlotFile(SlotName);
	}

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save Subsystem")
	void BeginSaveLoadSequence(FString SaveFileName, bool bSaving, bool bMultiplay, bool bLan);

	void EndSaveLoadSequence(bool bSuccess = true);
	const ULevel* GetRuntimeLevel(const AActor* Actor) const;
	FString ResolveSlotFile(const FString& RelativeName) const;
	void SetSlotIfValid(const FString& Slot);
	UFUNCTION(BlueprintPure, Category = "Streaming Level Save")
	FGuid GetSavedActorId(AActor* Actor) const;
	UFUNCTION(BlueprintPure, Category = "Streaming Level Save")
	AActor* FindSavedActor(FGuid Id) const;
	void ClearStagedGameplayFiles();

	UPROPERTY(BlueprintAssignable)
	FSaveGameDelegate OnSaveLoadFailed;

	UFUNCTION(BlueprintPure, Category = "Streaming Level Save Subsystem")
	bool IsAllowSaving() const;

	UFUNCTION(BlueprintPure, Category = "Streaming Level Save Subsystem")
	bool IsSaving() const;

	UFUNCTION(BlueprintPure, Category = "Streaming Level Save Subsystem")
	bool IsLoading() const;
	// Saving Loading ==========================

	TArray<FString> CollectTempSaveFiles();

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save Subsystem")
	TArray<FString> FindMetaDataFiles(FString MetaDataFileName);

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save Subsystem")
	void ClearAllTempFiles();

	UPROPERTY(BlueprintAssignable)
	FOnScreenshotCapturedBlueprint ScreenShotCaptured;

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save Subsystem")
	void TakeScreenshot();

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save Subsystem")
	UTexture2D* LoadScreenshot(FSaveGameScreenshotData PngData);

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save Subsystem")
	void AddDestroyedLevelActor(const FStreamingLevelActorData InData);

protected:
	// Used to identify current loaded save game slot name.
	FString CurrentSaveGameSlot;

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

private:
	friend class UStreamingLevelSaveWorldSubsystem;
	bool HasAuthority() const;
	bool ReadCell(const FString& Key, FStreamingLevelSaveData& Out);
	bool WriteCell(const FString& Key, FStreamingLevelSaveData& Data);
	bool CollectCells();
	void ClearSessionDirectory();
	void FailSequence();
	TSet<FString> DamagedCells;
	TSet<FString> FailedCaptures;
	FString SessionDirectory;
	FString StagingSlot;
	FString OperationSlot;
	FString PreviousSlot;
	FString PreparedSession;
	FString OperationLevels;
	TUniquePtr<FSystemWideCriticalSection> SlotLock;
	void ActivateSession(UWorld* World);
	TWeakObjectPtr<UWorld> OutgoingWorld;
	TWeakObjectPtr<UWorld> LoadedSlotWorld;
	bool bEndingSequence = false;
	bool bPreparedForCompletion = false;
	bool bCollecting = false;

	void OnScreenshotCaptured(int32 Width, int32 Height, const TArray<FColor>& Colors);

	void PostLoadMapWithWorld(UWorld* World);


};
