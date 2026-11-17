// Fill out your copyright notice in the Description page of Project Settings.


#include "StreamingLevelSaveInterface.h"

#include "StreamingLevelSaveLibrary.h"

FGuid IStreamingLevelSaveInterface::GetIdentityGuid_Implementation() const
{
	return UStreamingLevelSaveLibrary::GetIdentityGuidInternal(Cast<UObject>(this));
}

FInstancedStruct IStreamingLevelSaveInterface::GetSaveData_Implementation()
{
	return UStreamingLevelSaveLibrary::GetSaveDataInternal(Cast<UObject>(this));
}

void IStreamingLevelSaveInterface::LoadSaveData_Implementation(const FInstancedStruct& SaveData)
{
	UStreamingLevelSaveLibrary::LoadSaveDataInternal(Cast<UObject>(this), SaveData);
}

ULevel* IStreamingLevelSaveInterface::GetAssociateLevel_Implementation()
{
	return UStreamingLevelSaveLibrary::GetAssociateLevelInternal(Cast<UObject>(this));
}
