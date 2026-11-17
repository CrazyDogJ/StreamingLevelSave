#pragma once

#include "CoreMinimal.h"
#include "StructUtils/InstancedStruct.h"
#include "StreamingLevelSaveStructs.generated.h"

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
	UPROPERTY()
	bool bTickCheckCell = false;
	UPROPERTY()
	FName PreferredRuntimeGrid;
	UPROPERTY()
	FName PreferredDataLayer;
};

USTRUCT(BlueprintType)
struct FStreamingLevelSaveData
{
	GENERATED_BODY()

	/** Save destroyed datas for persistent actors. */
	UPROPERTY(BlueprintReadOnly)
	TArray<FGuid> DestroyedActors;

	/** Save datas for persistent actors and components. */
	UPROPERTY(BlueprintReadOnly)
	TMap<FGuid, FInstancedStruct> SaveDatas;
	
	UPROPERTY(BlueprintReadOnly)
	TArray<FStreamingLevelSaveRuntimeData> RuntimeActorsSaveDatas;

	UPROPERTY()
	TMap<FGuid, FTransform> PlacedTransforms;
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

// The original unversioned format used positional serialization for these three fields.
USTRUCT()
struct FStreamingLevelSaveLegacyData
{
	GENERATED_BODY()
	UPROPERTY()
	TArray<FGuid> DestroyedActors;
	UPROPERTY()
	TMap<FGuid, FInstancedStruct> SaveDatas;
	UPROPERTY()
	TArray<FStreamingLevelSaveRuntimeData> RuntimeActorsSaveDatas;
};
