#pragma once

#include "StreamingLevelSaveStructs.h"

namespace StreamingSaveFiles
{
	bool ReadCell(const FString& Path, FStreamingLevelSaveData& Out);
	bool WriteCell(const FString& Path, FStreamingLevelSaveData& Data);
	bool Recover(const FString& Path, bool bDirectory);
	bool Replace(const FString& Path, const FString& Prepared, bool bDirectory);
	bool CopyCells(const FString& From, const FString& To, bool bValidate);
	FString SlotFile(const FString& Folder, const FString& RelativeName);
}
