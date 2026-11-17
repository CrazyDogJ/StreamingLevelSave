// Fill out your copyright notice in the Description page of Project Settings.


#include "StreamingLevelSaveSequence.h"

#include "StreamingLevelSaveLibrary.h"
#include "StreamingLevelSaveFiles.h"
#include "StreamingLevelSaveSubsystem.h"

UStreamingLevelSaveSubsystem* UStreamingLevelSaveSequence::GetSubsystem() const
{
	// 修复：使用初始化时绑定的子系统，切图期间世界可能为空。
	return Subsystem;
}

FString UStreamingLevelSaveSequence::GetSaveSlotName(FString SlotName) const
{
	if (!Subsystem || Subsystem->SaveLoadSequence != this) return {};
	if (bProgressing) return Subsystem->ResolveSlotFile(SlotName);
	return UStreamingLevelSaveLibrary::IsSafePathSegment(SaveFileName) ? StreamingSaveFiles::SlotFile(SaveFileName, SlotName) : FString();
}

void UStreamingLevelSaveSequence::DeleteCurrentSaveFiles()
{
	if (!Subsystem || Subsystem->SaveLoadSequence != this) return;
	if (bSaving && bProgressing) Subsystem->ClearStagedGameplayFiles();
	else if (!bProgressing) UStreamingLevelSaveLibrary::DeleteSaveGame(SaveFileName, this);
}

void UStreamingLevelSaveSequence::SequenceFinish()
{
	if (Subsystem && Subsystem->SaveLoadSequence == this && bProgressing) Subsystem->EndSaveLoadSequence();
}

void UStreamingLevelSaveSequence::SequenceFailed()
{
	if (Subsystem && Subsystem->SaveLoadSequence == this && bProgressing) Subsystem->EndSaveLoadSequence(false);
}

class UWorld* UStreamingLevelSaveSequence::GetWorld() const
{
	if (const auto SaveSubsystem = Cast<UStreamingLevelSaveSubsystem>(GetOuter()))
	{
		return SaveSubsystem->GetGameInstance()->GetWorld();
	}
	
	return UObject::GetWorld();
}

bool UStreamingLevelSaveSequence::CheckSaveFileNameValid_Implementation(const FString& SlotName) const
{
	return UStreamingLevelSaveLibrary::IsDirectoryExistInSaveGame(SlotName);
}

bool UStreamingLevelSaveSequence::IsAllowSaving_Implementation() const
{
	return true;
}
