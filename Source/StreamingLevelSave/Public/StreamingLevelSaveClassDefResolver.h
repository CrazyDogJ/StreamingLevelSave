// Fill out your copyright notice in the Description page of Project Settings.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "StreamingLevelSaveClassDefResolver.generated.h"

UCLASS(Blueprintable)
class STREAMINGLEVELSAVE_API UStreamingLevelSaveClassDefResolver : public UObject
{
	GENERATED_BODY()
	
public:
	/** Called on the live actor at capture. Return a persistent asset. */
	UFUNCTION(BlueprintImplementableEvent, BlueprintCallable, Category="Streaming Level Save|Definition")
	UObject* GetStreamingActorDefinition(const AActor* Actor) const;

	/** Pure lookup on the implementing Blueprint's class default object, BEFORE spawn.
	 * Do not read instance state, use a world, or mutate the default object. */
	UFUNCTION(BlueprintImplementableEvent, BlueprintCallable, Category="Streaming Level Save|Definition")
	TSubclassOf<AActor> ResolveStreamingActorClass(UObject* Definition) const;
};
