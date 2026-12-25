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
