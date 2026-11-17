#pragma once

#include "CoreMinimal.h"
#include "StreamingLevelSaveComponent.h"
#include "StreamingLevelSaveStructs.h"
#include "StreamingLevelSaveInterface.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Engine/World.h"
#include "Tickable.h"
#include "HAL/CriticalSection.h"
#include "StreamingLevelSaveSubsystem.generated.h"

class UStreamingLevelSaveSequence;
class UStreamingLevelSaveComponent;

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FSaveGameDelegate);
DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnScreenshotCapturedBlueprint, FSaveGameScreenshotData, Data);

UCLASS()
class STREAMINGLEVELSAVE_API UStreamingLevelSaveSubsystem : public UGameInstanceSubsystem, public FTickableGameObject
{
	GENERATED_BODY()

public:
	static FStreamingLevelSaveData* GetOrAddCellSaveData(const FString& CellName, TMap<FString, FStreamingLevelSaveData>& InMapping);
	FStreamingLevelSaveData* GetOrAddTempCellSaveData(const FString& CellName);
	
	static void StoreRuntimeActor(AActor* Actor, FStreamingLevelSaveRuntimeData& RuntimeActorData);
	
	UPROPERTY(BlueprintAssignable)
	FSaveGameDelegate OnPreSave;

	UPROPERTY(BlueprintAssignable)
	FSaveGameDelegate OnSaveComplete;

	UPROPERTY(BlueprintAssignable)
	FSaveGameDelegate OnPreLoad;

	UPROPERTY(BlueprintAssignable)
	FSaveGameDelegate OnLoadComplete;
	
	UPROPERTY(BlueprintReadOnly)
	TSet<UStreamingLevelSaveComponent*> RuntimeActorComponents;
	
	UPROPERTY(BlueprintReadOnly)
	TMap<FString, FStreamingLevelSaveData> TempSaveDatas;

	UPROPERTY(BlueprintReadOnly)
	TSet<const ULevel*> VisibleStreamingLevels;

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
	void RegisterRuntimeComponent(UStreamingLevelSaveComponent* Component);
	void UnregisterRuntimeComponent(UStreamingLevelSaveComponent* Component);
	const ULevel* GetRuntimeLevel(const AActor* Actor) const;
	FString ResolveSlotFile(const FString& RelativeName) const;
	void SetSlotIfValid(const FString& Slot);
	UFUNCTION(BlueprintPure, Category = "Streaming Level Save")
	FGuid GetSavedActorId(AActor* Actor) const;
	UFUNCTION(BlueprintPure, Category = "Streaming Level Save")
	AActor* FindSavedActor(FGuid Id) const;
	void CaptureReferences(UObject* Source, TArray<FStreamingSavedReference>& Result) const;
	void RestoreReferences(UObject* Source, const TArray<FStreamingSavedReference>& Links);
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
	
	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save Subsystem")
	void AssignDelegates();

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save Subsystem")
	void RemoveDelegates();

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

	// Tickable Object Interface
	virtual void Tick(float DeltaTime);
	virtual ETickableTickType GetTickableTickType() const { return IsTemplate() ? ETickableTickType::Never : ETickableTickType::Conditional; }
	virtual bool IsTickable() const override { return !RuntimeActorComponents.IsEmpty(); }
	virtual UWorld* GetTickableGameObjectWorld() const override { return GetWorld(); }
	virtual TStatId GetStatId() const override;
	// Tickable Object Interface
	
private:
	bool HasAuthority() const;
	bool AcceptWorld(const UWorld* World) const;
	bool IsIgnored(const ULevel* Level) const;
	bool ReadCell(const FString& Key, FStreamingLevelSaveData& Out);
	bool WriteCell(const FString& Key, FStreamingLevelSaveData& Data);
	bool CollectCells();
	void ResetSession();
	void ClearSessionDirectory();
	bool IsPlacedActor(const AActor* Actor) const;
	bool SaveLevelInternal(const ULevel* Level, bool bOnlyCollect, const TMultiMap<const ULevel*, UStreamingLevelSaveComponent*>& Groups, FStreamingLevelSaveData* Written = nullptr);
	void LoadLevelInternal(const ULevel* Level);
	void RefreshAssignments(TMultiMap<const ULevel*, UStreamingLevelSaveComponent*>& Groups);
	const ULevel* ResolveLevel(const AActor* Actor, const UStreamingLevelSaveComponent* Component, const ULevel* Previous) const;
	void RestoreRuntimeActors(const ULevel* Level, FStreamingLevelSaveData& Data);
	void ApplyRuntimeData(AActor* Actor, const FStreamingLevelSaveRuntimeData& Data);
	static void StoreObjectUnsafe(UObject* Object, FInstancedStruct& SaveData);
	static void RestoreObjectUnsafe(UObject* Object, const FInstancedStruct& SaveData);
	static bool StoreActorComponents(const AActor* Actor, TMap<FGuid, FInstancedStruct>& Mappings);
	static void RestoreActorComponents(const AActor* Actor, const TMap<FGuid, FInstancedStruct>& Mappings);
	bool StorePersistentActors(const ULevel* Level, FStreamingLevelSaveData& Data);
	void RestorePersistentActors(const ULevel* Level, FStreamingLevelSaveData& Data);
	void AttachWorld(UWorld* World);
	void BeforeWorldBegins(UWorld* World);
	void BeforeLevelVisible(UWorld* World, const ULevelStreaming* Streaming, ULevel* Level);
	void DetachWorld(UWorld* World);
	void OnWorldInit(UWorld* World, const UWorld::InitializationValues Values);
	void OnWorldCleanup(UWorld* World, bool bSessionEnded, bool bCleanupResources);
	void StartLevel(ULevel* Level, UWorld* World);
	void RemoveLevels(const TArray<const ULevel*>& Levels, UWorld* World);
	void FailSequence();

	struct FRuntimeLocation
	{
		TWeakObjectPtr<const ULevel> Level;
		FVector Position = FVector::ZeroVector;
		uint32 Revision = 0;
	};
	TMap<TWeakObjectPtr<const AActor>, FRuntimeLocation> Locations;
	TMap<FGuid, TWeakObjectPtr<AActor>> LiveActors;
	TMap<TWeakObjectPtr<AActor>, FGuid> ActorIds;
	TMap<TWeakObjectPtr<UWorld>, FDelegateHandle> DestructionHandlers;
	TMap<TWeakObjectPtr<UObject>, TArray<FStreamingSavedReference>> DeferredReferences;
	TMap<FGuid, TWeakObjectPtr<AActor>> PlacedActors;
	void ResolveDeferredReferences();
	TSet<FString> DamagedCells;
	TSet<FString> DirtyCells;
	TSet<FString> FailedCaptures;
	TMap<FString, FString> LegacyFiles;
	TSet<const ULevel*> ActiveCaptures;
	friend class FStreamingSaveSpatialTest;
	friend class FStreamingSaveOperationTest;
	struct FSpatialCell
	{
		FString Key;
		FName Grid;
		TArray<FName> Layers;
		FBox Bounds;
		FTransform Transform;
		bool bIs2D = true;
	};
	TMap<const ULevel*, FSpatialCell> SpatialCells;
	TMap<const ULevel*, TWeakObjectPtr<UWorld>> LevelWorlds;
	struct FSpatialIndexEntry
	{
		const ULevel* Level;
		double MinX;
		double MaxX;
		double PrefixMaxX;
	};
	mutable TArray<FSpatialIndexEntry> SpatialIndex;
	mutable uint32 IndexedRevision = 0;
	uint32 Revision = 1;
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

	// Valid only during the synchronous FinishSpawning call, before the owner's Blueprint BeginPlay.
	TMap<AActor*, const FStreamingLevelSaveRuntimeData*> PendingRestore;
private:
	// Delegate bindings ======
	UFUNCTION()
	void OnLevelActorDestroyed(AActor* DestroyedActor);

	void OnScreenshotCaptured(int32 Width, int32 Height, const TArray<FColor>& Colors);

	void PostLoadMapWithWorld(UWorld* World);

	
	void LevelAddedToWorld(ULevel* Level, UWorld* World);
	void PreLevelRemovedFromWorld(ULevel* Level, UWorld* World);
	// Delegate bindings ======
};
