#pragma once

#include "CoreMinimal.h"
#include "StructUtils/InstancedStruct.h"
#include "StreamingLevelSaveStructs.generated.h"

USTRUCT()
struct FStreamingPhysicsCheckpoint
{
	GENERATED_BODY()

	UPROPERTY()
	FTransform Transform;

	UPROPERTY()
	FString CellKey;
};

USTRUCT(BlueprintType)
struct FStreamingLevelSaveRuntimeData
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly)
	TSoftClassPtr<AActor> ActorClass;

	UPROPERTY(BlueprintReadOnly)
	FTransform ActorTransform;

	UPROPERTY(BlueprintReadOnly)
	FVector ActorVelocity = FVector::ZeroVector;

	UPROPERTY(BlueprintReadOnly)
	TMap<FGuid, FInstancedStruct> Components;

	UPROPERTY(BlueprintReadOnly)
	FInstancedStruct AdditionalData;

	UPROPERTY()
	FGuid InstanceId;
	UPROPERTY()
	FName SavedName;
	UPROPERTY()
	FVector AngularVelocity = FVector::ZeroVector;
	UPROPERTY()
	bool bSimulatingPhysics = false;
	UPROPERTY()
	bool bHasPhysicsState = false;
	UPROPERTY()
	bool bRigidBodyAwake = true;
	/** Empty unless this actor has a saved cell position. */
	UPROPERTY()
	FInstancedStruct PhysicsCheckpoint;
	UPROPERTY()
	FName PreferredRuntimeGrid;
	UPROPERTY()
	FName PreferredDataLayer;

	// Allow a definition to resolve to a new actor class.
	UPROPERTY(BlueprintReadOnly)
	TSoftObjectPtr<UObject> ActorDefinition;
};

USTRUCT()
struct FStreamingPlacedRecord
{
	GENERATED_BODY()

	UPROPERTY()
	FInstancedStruct Actor;

	UPROPERTY()
	TMap<FGuid, FInstancedStruct> Components;
};

USTRUCT(BlueprintType)
struct FStreamingLevelSaveData
{
	GENERATED_BODY()

	/** Save destroyed datas for persistent actors. */
	UPROPERTY(BlueprintReadOnly)
	TSet<FGuid> DestroyedActors;

	/** Each component key is local to a single placed actor. */
	UPROPERTY()
	TMap<FGuid, FStreamingPlacedRecord> SaveDatas;

	UPROPERTY(BlueprintReadOnly)
	TArray<FStreamingLevelSaveRuntimeData> RuntimeActorsSaveDatas;
};

USTRUCT(BlueprintType)
struct FSaveGameScreenshotData
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly)
	TArray<uint8> Data;
};

USTRUCT(BlueprintType)
struct FStreamingLevelActorData
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly)
	FString LevelName;

	UPROPERTY(BlueprintReadOnly)
	FGuid ActorGuid;

	bool IsValid() const
	{
		return !LevelName.IsEmpty() && ActorGuid.IsValid();
	}
};
