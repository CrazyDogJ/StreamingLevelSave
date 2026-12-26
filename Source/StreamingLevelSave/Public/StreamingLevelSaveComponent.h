// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "StreamingLevelSaveComponent.generated.h"

class UStreamingLevelSaveWorldSubsystem;

UCLASS(ClassGroup=(Custom), meta=(BlueprintSpawnableComponent))
class STREAMINGLEVELSAVE_API UStreamingLevelSaveComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UStreamingLevelSaveComponent();

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Streaming Level Save")
	bool bSave = true;

	/** Extend only the Z range of the nearest original cell in this XY column. For saved structures. */
	UPROPERTY(BlueprintReadOnly, EditAnywhere, Category = "Streaming Level Save", meta=(EditCondition="bSave"))
	bool bAffectCellBounds = false;

	/** Call after moving, resizing or replacing the collision of a bounds contributor. */
	UFUNCTION(BlueprintCallable, Category = "Streaming Level Save")
	void RefreshCellBounds();

	/** Track a recovery point for simulated runtime items. Only Recover Physics Actor moves the item. */
	UPROPERTY(BlueprintSetter=SetTrackSafeLocation, EditAnywhere, Category = "Streaming Level Save|Physics", meta=(EditCondition="bSave"))
	bool bTrackSafeLocation = false;

	UFUNCTION(BlueprintSetter)
	void SetTrackSafeLocation(bool bEnabled);

	/** Optional disambiguation when more than one spatial cell contains this actor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Streaming Level Save")
	FName PreferredRuntimeGrid;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Streaming Level Save")
	FName PreferredDataLayer;

	FGuid InstanceId;

protected:
	UStreamingLevelSaveWorldSubsystem* GetSubsystem() const;

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
};
