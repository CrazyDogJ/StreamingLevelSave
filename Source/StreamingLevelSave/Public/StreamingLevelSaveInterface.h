// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/Interface.h"
#include "StreamingLevelSaveInterface.generated.h"

USTRUCT()
struct FStreamingSavedReference
{
	GENERATED_BODY()
	UPROPERTY()
	FName Property;
	UPROPERTY()
	int32 Index = 0;
	UPROPERTY()
	FGuid Target;
	UPROPERTY()
	FString Subobject;
};

USTRUCT(BlueprintType)
struct STREAMINGLEVELSAVE_API FObjectDefaultSaveData
{
	GENERATED_BODY()

	FObjectDefaultSaveData() {}
	explicit FObjectDefaultSaveData(UObject* ObjectToSave);
	void LoadSaveData(UObject* ObjectToLoad) const;

	UPROPERTY(SaveGame)
	TArray<FStreamingSavedReference> References;
	UPROPERTY(BlueprintReadOnly, SaveGame)
	TArray<uint8> Data;
};

USTRUCT()
struct FStreamingSaveField
{
	GENERATED_BODY()

	UPROPERTY()
	FName Name;
	UPROPERTY()
	FString Type;
	UPROPERTY()
	TArray<uint8> Bytes;
};

// Default deltas and custom structs have distinct payload types.
USTRUCT()
struct FStreamingSaveDelta
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FStreamingSaveField> Properties;
	UPROPERTY()
	TArray<FStreamingSavedReference> References;
};

UINTERFACE(BlueprintType)
class UStreamingLevelSaveInterface : public UInterface
{
	GENERATED_BODY()
};

class STREAMINGLEVELSAVE_API IStreamingLevelSaveInterface
{
	GENERATED_BODY()

	// Add interface functions to this class. This is the class that will be inherited to implement this interface.
public:
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "Streaming Level Save")
	FGuid GetIdentityGuid() const;
	virtual FGuid GetIdentityGuid_Implementation() const;

	/** Return a valid struct only for custom persistence. An empty result selects automatic SaveGame deltas. */
	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "Streaming Level Save")
	FInstancedStruct GetSaveData();
	virtual FInstancedStruct GetSaveData_Implementation();

	/** Called before deferred construction for runtime actors, or before a streamed level becomes visible.
	 * Only initialize properties needed by construction here. Components may not exist yet. */
	UFUNCTION(BlueprintNativeEvent, Category = "Streaming Level Save")
	void PrepareForStreamingRestore(const FInstancedStruct& SaveData);
	virtual void PrepareForStreamingRestore_Implementation(const FInstancedStruct& SaveData) {}

	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "Streaming Level Save")
	void LoadSaveData(const FInstancedStruct& SaveData);
	virtual void LoadSaveData_Implementation(const FInstancedStruct& SaveData);

	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "Streaming Level Save")
	void PostLoadSaveData();
	virtual void PostLoadSaveData_Implementation() {}

	UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category = "Streaming Level Save")
	ULevel* GetAssociateLevel();
	virtual ULevel* GetAssociateLevel_Implementation();
};
