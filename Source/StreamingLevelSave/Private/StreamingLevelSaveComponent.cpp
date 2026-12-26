// Fill out your copyright notice in the Description page of Project Settings.

#include "StreamingLevelSaveComponent.h"

#include "StreamingLevelSaveLibrary.h"
#include "StreamingLevelSaveWorldSubsystem.h"

#define LIBRARY UStreamingLevelSaveLibrary
#define SUBSYSTEM UStreamingLevelSaveWorldSubsystem

UStreamingLevelSaveComponent::UStreamingLevelSaveComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
}

SUBSYSTEM* UStreamingLevelSaveComponent::GetSubsystem() const
{
	// 修复：退出世界期间不再假定 GameInstance 存在。
	return UWorld::GetSubsystem<SUBSYSTEM>(GetWorld());
}

void UStreamingLevelSaveComponent::BeginPlay()
{
	if (auto* Sub = GetSubsystem(); Sub && LIBRARY::IsRuntimeObject(this) && GetWorld()->GetNetMode() != NM_Client)
		Sub->RegisterRuntimeComponent(this);
	Super::BeginPlay();
}

void UStreamingLevelSaveComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (auto* Sub = GetSubsystem()) Sub->UnregisterRuntimeComponent(this);
	Super::EndPlay(EndPlayReason);
}

void UStreamingLevelSaveComponent::RefreshCellBounds()
{
	if (auto* Sub = GetSubsystem()) Sub->bBoundsDirty = true;
}

void UStreamingLevelSaveComponent::SetTrackSafeLocation(bool bEnabled)
{
	bTrackSafeLocation = bEnabled;
	if (auto* Sub = GetSubsystem(); Sub && Sub->RuntimeComponents.Contains(this)) Sub->TrackItem(this);
}
