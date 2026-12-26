// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "StreamingLevelSaveSequence.h"
#include "UObject/Object.h"
#include "StreamingLevelSaveSettings.generated.h"

class UStreamingLevelSaveClassDefResolver;

UENUM()
enum class EStreamingLevelSaveBoundsMode : uint8
{
	Auto UMETA(DisplayName="Auto (follow cell)"),
	Force2D UMETA(DisplayName="2D (XY only)"),
	Force3D UMETA(DisplayName="3D (XYZ)")
};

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

	/** Assign runtime actors by the center of their colliding components. Auto follows the cell's dimensionality. */
	UPROPERTY(Config, EditAnywhere, Category="Runtime Actors", meta=(DisplayName="Runtime Cell Bounds Mode"))
	EStreamingLevelSaveBoundsMode RuntimeCellBoundsMode = EStreamingLevelSaveBoundsMode::Auto;

	/** Expand both the top and bottom of 3D cells by this distance. Does not affect World Partition streaming. */
	UPROPERTY(Config, EditAnywhere, Category="Runtime Actors", meta=(DisplayName="Runtime Cell Z Offset", ClampMin="0", Units="cm"))
	float RuntimeCellZOffset = 0.f;

	/** Class mapping for resolver. */
	UPROPERTY(Config, EditAnywhere)
	TSoftClassPtr<UStreamingLevelSaveClassDefResolver> ProjectClassDefinitionResolver;

	const UStreamingLevelSaveClassDefResolver* GetResolverCDO() const;
};
