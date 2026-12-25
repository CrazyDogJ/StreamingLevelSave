// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "StreamingLevelSaveSequence.h"
#include "UObject/Object.h"
#include "StreamingLevelSaveSettings.generated.h"

class UStreamingLevelSaveClassDefResolver;

UCLASS(Config = StreamingLevelSave, DefaultConfig)
class STREAMINGLEVELSAVE_API UStreamingLevelSaveSettings : public UObject
{
	GENERATED_BODY()

public:
	static bool GetEnableSaveLoad();
	static bool GetClearTempFilesOnEndGame();
	static TSubclassOf<UStreamingLevelSaveSequence> GetDefaultSaveSequenceClass();
	static FString GetTempFileFolder();

public:
	UPROPERTY(Config, EditAnywhere)
	bool bEnableSaveLoad = true;

	UPROPERTY(Config, EditAnywhere)
	bool bClearTempFilesOnEndGame = false;

	UPROPERTY(Config, EditAnywhere)
	TSoftClassPtr<UStreamingLevelSaveSequence> DefaultSaveSequenceClass;

	UPROPERTY(Config, EditAnywhere)
	TArray<FString> IgnoreLevelNames = {TEXT("Untitled_0")};

	UPROPERTY(Config, EditAnywhere)
	TArray<FString> PostLoadMapClearTemp = {};

	UPROPERTY(Config, EditAnywhere)
	FString TempSaveFilesFolder = "TempLevels";

	UPROPERTY(Config, EditAnywhere)
	TSoftObjectPtr<UWorld> DefaultOpenWorldLevel = nullptr;

	/** World-space distance in cm to any player. Zero disables deferred activation. */
	UPROPERTY(Config, EditAnywhere, Category="Physics", meta=(ClampMin="0", Units="cm"))
	float PhysicsActivationRadius = 8000.f;

	UPROPERTY(Config, EditAnywhere, Category="Physics", meta=(ClampMin="0.05", Units="s"))
	float PhysicsActivationInterval = 0.25f;

	/** Class mapping for resolver. */
	UPROPERTY(Config, EditAnywhere)
	TSoftClassPtr<UStreamingLevelSaveClassDefResolver> ProjectClassDefinitionResolver;

	const UStreamingLevelSaveClassDefResolver* GetResolverCDO() const;
};
