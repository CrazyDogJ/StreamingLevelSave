#pragma once

#include "CoreMinimal.h"
#include "StreamingLevelSaveInterface.h"
#include "StreamingLevelSaveStructs.h"
#include "Subsystems/WorldSubsystem.h"
#include "UObject/WeakFieldPtr.h"
#include "StreamingLevelSaveWorldSubsystem.generated.h"

class UStreamingLevelSaveComponent;
class UStreamingLevelSaveSubsystem;

/** One registry per authoritative world. The game instance owns only session files and slot transactions. */
UCLASS()
class STREAMINGLEVELSAVE_API UStreamingLevelSaveWorldSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	virtual bool ShouldCreateSubsystem(UObject* Outer) const override;
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void PostInitialize() override;
	virtual void Deinitialize() override;

	void RegisterRuntimeComponent(UStreamingLevelSaveComponent* Component);
	void UnregisterRuntimeComponent(UStreamingLevelSaveComponent* Component);
	const ULevel* GetRuntimeLevel(const AActor* Actor) const;
	FGuid GetSavedActorId(AActor* Actor) const;
	AActor* FindSavedActor(FGuid Id) const;
	void CaptureReferences(UObject* Source, TArray<FStreamingSavedReference>& Result) const;
	void RestoreReferences(UObject* Source, const TArray<FStreamingSavedReference>& Links);

private:
	friend class UStreamingLevelSaveComponent;
	friend class UStreamingLevelSaveSubsystem;
	friend class UStreamingLevelSaveLibrary;
	TMap<TWeakObjectPtr<const AActor>, FGuid> InstanceGuids;
	FGuid InstanceGuid(const AActor* Actor);
	UStreamingLevelSaveSubsystem* Session() const;
	bool Ready();
	bool Accepts(const ULevel* Level) const;
	void BeforeWorldBegins();
	void BeforeVisible(UWorld* World, const ULevelStreaming* Streaming, ULevel* Level);
	void StartLevel(ULevel* Level, UWorld* World);
	void RemoveLevel(ULevel* Level, UWorld* World);
	void ActorDestroyed(AActor* Actor);
	bool Capture(const ULevel* Removing);
	void ResetProgress();
	bool ReloadInPlace();
	void MarkDestroyed(FGuid Id);

	FDelegateHandle DestructionHandler;
	FString WorldKey;
	bool bInitializedStore = false;
	bool bCapturing = false;
	bool bResetting = false;
	bool bLeaving = false;

	UPROPERTY()
	FStreamingLevelSaveData Placed;
	UPROPERTY()
	TMap<const ULevel*, FStreamingLevelSaveData> Visible;
	TMap<const ULevel*, TArray<TWeakObjectPtr<AActor>>> Prepared;
	TMap<FGuid, TWeakObjectPtr<AActor>> PlacedActors;
	TMap<TWeakObjectPtr<AActor>, FGuid> PlacedIds;
	TMap<TWeakObjectPtr<UObject>, TArray<FStreamingSavedReference>> DeferredReferences;
	void ResolveDeferredReferences();

	// Only participating classes and objects pay for a snapshot.
	using FSnapshot = TMap<FName, TArray<uint8>>;
	TMap<TWeakObjectPtr<UObject>, FSnapshot> Baselines;
	TMap<TWeakObjectPtr<UClass>, TArray<TWeakFieldPtr<FProperty>>> ClassFields;
	const TArray<TWeakFieldPtr<FProperty>>& Fields(UClass* Class);
	bool Participates(UObject* Object);
	bool IsPlacedActor(const AActor* Actor) const;
	void PreparePlaced(ULevel* Level);
	void RestorePlaced(ULevel* Level);
	bool SavePlaced(const ULevel* Level);
	void Snapshot(UObject* Object);
	void RestoreDefaults();
	void PruneSnapshots();
	bool StoreObject(UObject* Object, FInstancedStruct& Out);
	void RestoreObject(UObject* Object, const FInstancedStruct* Data);
	bool StoreComponents(AActor* Actor, TMap<FGuid, FInstancedStruct>& Out);
	void RestoreComponents(AActor* Actor, const TMap<FGuid, FInstancedStruct>& Data);

	TSet<TWeakObjectPtr<UStreamingLevelSaveComponent>> RuntimeComponents;
	TMap<TWeakObjectPtr<const AActor>, TWeakObjectPtr<const ULevel>> Locations;
	TMap<FGuid, TWeakObjectPtr<AActor>> LiveActors;
	TMap<TWeakObjectPtr<AActor>, FGuid> ActorIds;
	TMap<AActor*, const FStreamingLevelSaveRuntimeData*> PendingRestore;
	struct FAssignment
	{
		UStreamingLevelSaveComponent* Marker;
		bool bUseCheckpoint;
	};
	using FGroups = TMultiMap<const ULevel*, FAssignment>;
	void RefreshAssignments(FGroups& Groups, const ULevel* Removing);
	const ULevel* ResolveLevel(const AActor* Actor, const UStreamingLevelSaveComponent* Component, const ULevel* Previous) const;
	bool StoreRuntimeActor(UStreamingLevelSaveComponent* Marker, FStreamingLevelSaveRuntimeData& Data);
	void RestoreRuntimeActors(const ULevel* Level, FStreamingLevelSaveData& Data);
	void ApplyRuntimeData(AActor* Actor, const FStreamingLevelSaveRuntimeData& Data);

	struct FRecovery
	{
		TWeakObjectPtr<UStreamingLevelSaveComponent> Marker;
		FTransform Spawn;
		FStreamingPhysicsCheckpoint Checkpoint;
		double RetryAfter = 0.;
		bool bInitialized = false;
	};
	TMap<TWeakObjectPtr<AActor>, FRecovery> Recovery;
	FTimerHandle RecoveryTimer;
	void TrackItem(UStreamingLevelSaveComponent* Marker);
	void SampleItems();
	bool RecoverPhysicsActor(AActor* Actor);
	void RestorePhysics(AActor* Actor, const FStreamingLevelSaveRuntimeData& Data);

	enum class ECellQuery { Owner, Nearest, Checkpoint };
	const ULevel* FindCell(const FVector& Position, const UStreamingLevelSaveComponent* Marker, ECellQuery Query) const;
	mutable bool bBoundsDirty = true;
	void UpdateCellBounds() const;

	struct FSpatialCell
	{
		FString Key;
		FName Grid;
		TArray<FName> Layers;
		FBox Bounds;
		FBox ContentBounds;
		mutable FBox DynamicBounds;
		FTransform Transform;
		bool bIs2D = true;
		const FBox& OriginalHeight() const { return bIs2D ? ContentBounds : Bounds; }
	};
	TMap<const ULevel*, FSpatialCell> SpatialCells;
	bool FindLanding(const FSpatialCell& Cell, AActor* Actor, const FTransform& Pose, FTransform& Out) const;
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
};
