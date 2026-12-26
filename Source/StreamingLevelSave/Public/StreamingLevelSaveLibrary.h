#pragma once

#include "CoreMinimal.h"
#include "StreamingLevelSaveInterface.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "StreamingLevelSaveLibrary.generated.h"

UCLASS()
class STREAMINGLEVELSAVE_API UStreamingLevelSaveLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	static bool IsSafePathSegment(const FString& Value);
	static FString GetTempFileFolder();
	static FString GetTempFileDir();
	static FString MakeTempFilePath(const FString& TempFileName);

	static FString MakeSaveGameFolder(FString SaveGameName);
	static FString MakeSaveGameDir(FString SaveGameName);

	static FString GetLevelName(const FString& PackageName);
	static FString GetLevelName(const ULevel* Level);
	static FString GetWorldKey(const UWorld* World);

	/** Check given actor is a runtime actor. */
	UFUNCTION(BlueprintPure, Category = "Streaming Level Save")
	static bool IsRuntimeObject(const UObject* InObject);

	/** Call before the parent FellOutOfWorld. True means the body was relocated to a clear surface and put to sleep.
	 * False leaves normal fallback handling to the caller. Requires Track Safe Location. */
	UFUNCTION(BlueprintCallable, BlueprintAuthorityOnly, Category="Streaming Level Save|Physics", meta=(DefaultToSelf="Actor"))
	static bool RecoverPhysicsActor(AActor* Actor);

	/** Check given object should be saved. */
	static FGuid GetObjectId(const UObject* Object);

	/** Serialize object with default logic. */
	static FObjectDefaultSaveData GetObjectDefaultSaveData(UObject* Object);

	/** Get associate level by default logic.
	 * Persistent actor : Actor->GetLevel()
	 * Runtime actor : GetOverlappedWorldPartitionRuntimeCell2D()
	 * No WP : Actor->GetWorld()->GetCurrentLevel()
	 */
	static ULevel* GetAssociateLevelDefault(const AActor* Actor);

	/** Init determined guid with given string. */
	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save")
	static void InitGuidFromString(FString String, UPARAM(ref)FGuid& Guid);

public:
	// Interface ============
	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save|Interface")
	static FGuid GetIdentityGuidInternal(const UObject* Object);

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save|Interface")
	static FInstancedStruct GetSaveDataInternal(UObject* Object);

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save|Interface")
	static void LoadSaveDataInternal(UObject* Object, const FInstancedStruct& SaveData);

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save|Interface")
	static ULevel* GetAssociateLevelInternal(UObject* Object);
	// Interface ============

	UFUNCTION(BlueprintPure, Category = "Streaming Level Save|Save Game")
	static FString GetUniqueNetIdString(const FUniqueNetIdRepl& NetId);

	UFUNCTION(BlueprintPure, Category = "Streaming Level Save|Save Game")
	static bool IsDirectoryExistInSaveGame(FString DirectoryName);

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save", meta=(WorldContext="WorldContextObject"))
	static bool DeleteSaveGame(FString SaveGameName, const UObject* WorldContextObject = nullptr);

	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save")
	static bool GetLevelActorData(AActor* Actor, FStreamingLevelActorData& OutData);

	UFUNCTION(BlueprintPure, Category = "Streaming Level Save")
	static TSoftObjectPtr<UWorld> GetProjectDefaultWorld();

	UFUNCTION(BlueprintPure, Category = "Streaming Level Save")
	static FString GetProjectDefaultWorldURL();
};
