#include "StreamingLevelSaveFiles.h"
#include "StreamingLevelSaveLibrary.h"
#include "HAL/PlatformFileManager.h"
#include "Misc/Crc.h"
#include "Misc/EngineVersion.h"
#include "Misc/FileHelper.h"
#include "Serialization/CustomVersion.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"

namespace StreamingSaveFiles
{
namespace
{
	constexpr uint32 Magic = 0x534C5343;
	constexpr uint32 FormatVersion = 1;

	FString BackupPath(const FString& Path)
	{
		return FPaths::GetPath(Path) / (TEXT(".sls-prev-") + FPaths::GetCleanFilename(Path));
	}
}

bool Recover(const FString& Path, bool bDirectory)
{
	auto& Files = FPlatformFileManager::Get().GetPlatformFile();
	const FString Backup = BackupPath(Path);
	const bool bHasBackup = bDirectory ? Files.DirectoryExists(*Backup) : Files.FileExists(*Backup);
	if (!bHasBackup) return true;
	const bool bHasCurrent = bDirectory ? Files.DirectoryExists(*Path) : Files.FileExists(*Path);
	if (!bHasCurrent) return Files.MoveFile(*Path, *Backup);
	return bDirectory ? Files.DeleteDirectoryRecursively(*Backup) : Files.DeleteFile(*Backup);
}

bool Replace(const FString& Path, const FString& Prepared, bool bDirectory)
{
	auto& Files = FPlatformFileManager::Get().GetPlatformFile();
	if (!Recover(Path, bDirectory)) return false;
	const bool bHadCurrent = bDirectory ? Files.DirectoryExists(*Path) : Files.FileExists(*Path);
	const FString Backup = BackupPath(Path);
	if (bHadCurrent && !Files.MoveFile(*Backup, *Path)) return false;
	if (!Files.MoveFile(*Path, *Prepared))
	{
		if (bHadCurrent && !Files.MoveFile(*Path, *Backup))
			UE_LOG(LogTemp, Error, TEXT("StreamingLevelSave: recovery copy retained at %s"), *Backup);
		return false;
	}
	if (bHadCurrent) Recover(Path, bDirectory);
	return true;
}

bool WriteCell(const FString& Path, FStreamingLevelSaveData& Data)
{
	TArray<uint8> Payload;
	FMemoryWriter Writer(Payload, true);
	FObjectAndNameAsStringProxyArchive Ar(Writer, false);
	Ar.ArNoDelta = true;
	FStreamingLevelSaveData::StaticStruct()->SerializeItem(Ar, &Data, nullptr);
	if (Ar.IsError() || Writer.IsError()) return false;

	TArray<uint8> Bytes;
	FMemoryWriter Header(Bytes, true);
	uint32 Tag = Magic, Version = FormatVersion;
	uint32 Checksum = 0;
	int32 Size = 0;
	FPackageFileVersion PackageVersion = Ar.UEVer();
	FEngineVersion EngineVersion = FEngineVersion::Current();
	FCustomVersionContainer Versions = Ar.GetCustomVersions();
	Header << Tag << Version << Size << Checksum << PackageVersion << EngineVersion;
	Versions.Serialize(Header);
	Header.Serialize(Payload.GetData(), Payload.Num());
	constexpr int32 PrefixSize = sizeof(uint32) * 4;
	Size = Bytes.Num() - PrefixSize;
	Checksum = FCrc::MemCrc32(Bytes.GetData() + PrefixSize, Size);
	Header.Seek(sizeof(uint32) * 2);
	Header << Size << Checksum;
	const FString Prepared = Path + TEXT(".writing");
	return !Header.IsError() && FFileHelper::SaveArrayToFile(Bytes, *Prepared) && Replace(Path, Prepared, false);
}

bool ReadCell(const FString& Path, FStreamingLevelSaveData& Out)
{
	TArray<uint8> Bytes;
	if (!Recover(Path, false) || !FFileHelper::LoadFileToArray(Bytes, *Path) || Bytes.Num() < 4) return false;
	FMemoryReader Reader(Bytes, true);
	Reader.ArMaxSerializeSize = Bytes.Num();
	uint32 Tag = 0;
	Reader << Tag;
	FStreamingLevelSaveData Result;
	if (Tag == Magic)
	{
		uint32 Version = 0, Checksum = 0;
		int32 Size = 0;
		Reader << Version << Size << Checksum;
		// Validate the whole body before parsing variable-length strings or custom versions.
		if (Reader.IsError() || Version != FormatVersion || Size <= 0 || Size != Reader.TotalSize() - Reader.Tell() ||
			FCrc::MemCrc32(Bytes.GetData() + Reader.Tell(), Size) != Checksum) return false;
		FPackageFileVersion PackageVersion;
		FEngineVersion EngineVersion;
		FCustomVersionContainer Versions;
		Reader << PackageVersion << EngineVersion;
		Versions.Serialize(Reader);
		if (Reader.IsError()) return false;
		Reader.SetUEVer(PackageVersion);
		Reader.SetEngineVer(EngineVersion);
		Reader.SetCustomVersions(Versions);
		FObjectAndNameAsStringProxyArchive Ar(Reader, true);
		FStreamingLevelSaveData::StaticStruct()->SerializeItem(Ar, &Result, nullptr);
		if (Ar.IsError()) return false;
	}
	else
	{
		Reader.Seek(0);
		FStreamingLevelSaveLegacyData Old;
		FObjectAndNameAsStringProxyArchive Ar(Reader, true);
		FStreamingLevelSaveLegacyData::StaticStruct()->SerializeBin(Ar, &Old);
		if (Ar.IsError()) return false;
		Result.DestroyedActors = MoveTemp(Old.DestroyedActors);
		Result.SaveDatas = MoveTemp(Old.SaveDatas);
		Result.RuntimeActorsSaveDatas = MoveTemp(Old.RuntimeActorsSaveDatas);
	}
	if (Reader.IsError() || Reader.Tell() != Reader.TotalSize()) return false;
	Out = MoveTemp(Result);
	return true;
}

bool CopyCells(const FString& From, const FString& To, bool bValidate)
{
	auto& Files = FPlatformFileManager::Get().GetPlatformFile();
	if (!Files.DirectoryExists(*From) || !Files.CreateDirectoryTree(*To)) return false;
	// Recover a cell whose previous process stopped between the two renames.
	TArray<FString> Names;
	IFileManager::Get().FindFiles(Names, *From, TEXT("sav"));
	for (const FString& Name : Names)
	{
		if (Name.StartsWith(TEXT(".sls-prev-")) && !Recover(From / Name.Mid(10), false)) return false;
	}
	Names.Reset();
	IFileManager::Get().FindFiles(Names, *From, TEXT("sav"));
	for (const FString& Name : Names)
	{
		if (!UStreamingLevelSaveLibrary::IsSafePathSegment(Name)) return false;
		FStreamingLevelSaveData Data;
		if ((bValidate && !ReadCell(From / Name, Data)) || !Files.CopyFile(*(To / Name), *(From / Name))) return false;
	}
	return true;
}

FString SlotFile(const FString& Folder, const FString& RelativeName)
{
	TArray<FString> Parts;
	RelativeName.ParseIntoArray(Parts, TEXT("/"), false);
	if (Folder.IsEmpty() || Parts.IsEmpty()) return {};
	for (const auto& Part : Parts)
		if (!UStreamingLevelSaveLibrary::IsSafePathSegment(Part)) return {};
	return Folder / RelativeName;
}
}
