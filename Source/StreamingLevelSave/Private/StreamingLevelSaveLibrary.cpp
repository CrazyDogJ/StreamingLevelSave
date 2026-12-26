#include "StreamingLevelSaveLibrary.h"

#include "StreamingLevelSaveInterface.h"
#include "StreamingLevelSaveSettings.h"
#include "StreamingLevelSaveFiles.h"
#include "StreamingLevelSaveSubsystem.h"
#include "StreamingLevelSaveWorldSubsystem.h"
#include "WorldPartition/ActorInstanceGuids.h"
#include "WorldPartition/WorldPartitionRuntimeCell.h"
#include "Misc/PackageName.h"

bool UStreamingLevelSaveLibrary::IsSafePathSegment(const FString& Value)
{
	if (Value.IsEmpty() || Value.Len() > 180 || Value.StartsWith(TEXT(".")) || Value.EndsWith(TEXT(".")) ||
		Value != Value.TrimStartAndEnd() || Value != FPaths::MakeValidFileName(Value) ||
		Value.Contains(TEXT("/")) || Value.Contains(TEXT("\\")) || Value.Contains(TEXT(":"))) return false;
	const FString Device = Value.Left(Value.Find(TEXT(".")) == INDEX_NONE ? Value.Len() : Value.Find(TEXT("."))).ToUpper();
	return Device != TEXT("CON") && Device != TEXT("PRN") && Device != TEXT("AUX") && Device != TEXT("NUL") &&
		!(Device.Len() == 4 && (Device.StartsWith(TEXT("COM")) || Device.StartsWith(TEXT("LPT"))) && FChar::IsDigit(Device[3]));
}

FString UStreamingLevelSaveLibrary::GetTempFileFolder()
{
	const FString Configured = UStreamingLevelSaveSettings::GetTempFileFolder();
	return FPaths::ProjectSavedDir() / TEXT("StreamingLevelSave") / (IsSafePathSegment(Configured) ? Configured : TEXT("TempLevels"));
}

FString UStreamingLevelSaveLibrary::GetTempFileDir()
{
	return GetTempFileFolder() + "/";
}

FString UStreamingLevelSaveLibrary::MakeTempFilePath(const FString& TempFileName)
{
	return IsSafePathSegment(TempFileName) ? GetTempFileDir() + TempFileName + ".sav" : FString();
}

FString UStreamingLevelSaveLibrary::MakeSaveGameFolder(FString SaveGameName)
{
	return IsSafePathSegment(SaveGameName) ? FPaths::ProjectSavedDir() / TEXT("SaveGames") / SaveGameName : FString();
}

FString UStreamingLevelSaveLibrary::MakeSaveGameDir(FString SaveGameName)
{
	const FString Path = MakeSaveGameFolder(SaveGameName);
	return Path.IsEmpty() ? FString() : Path + TEXT("/");
}

FString UStreamingLevelSaveLibrary::GetLevelName(const FString& PackageName)
{
	return FPackageName::GetShortName(UWorld::RemovePIEPrefix(PackageName));
}

FString UStreamingLevelSaveLibrary::GetWorldKey(const UWorld* World)
{
	if (!World) return {};
	const FString Package = UWorld::RemovePIEPrefix(World->GetOutermost()->GetName());
	return TEXT("World_") + FGuid::NewDeterministicGuid(Package).ToString();
}

FString UStreamingLevelSaveLibrary::GetLevelName(const ULevel* Level)
{
	if (!Level) return {};
	FString Id = UWorld::RemovePIEPrefix(Level->GetOutermost()->GetName());
	if (const auto* Cell = Cast<UWorldPartitionRuntimeCell>(Level->GetWorldPartitionRuntimeCell()); Cell && Cell->GetGuid().IsValid())
		Id = Cell->GetGuid().ToString() + FActorInstanceGuid::GetLevelInstanceGuid(const_cast<ULevel*>(Level)).ToString();
	return TEXT("Cell_") + FGuid::NewDeterministicGuid(GetWorldKey(Level->GetWorld()) + TEXT("|") + Id).ToString();
}

bool UStreamingLevelSaveLibrary::RecoverPhysicsActor(AActor* Actor)
{
	if (!IsValid(Actor) || !Actor->HasAuthority()) return false;
	auto* Registry = UWorld::GetSubsystem<UStreamingLevelSaveWorldSubsystem>(Actor->GetWorld());
	return Registry && Registry->RecoverPhysicsActor(Actor);
}

bool UStreamingLevelSaveLibrary::IsRuntimeObject(const UObject* InObject)
{
	// 修复：空对象或已脱离所有者的组件没有运行时分类。
	if (!IsValid(InObject)) return false;
	// If comp using actor's result.
	if (const auto Comp = Cast<UActorComponent>(InObject))
	{
		return Comp->GetOwner() && !Comp->GetOwner()->HasAnyFlags(RF_WasLoaded);
	}

	return !InObject->HasAnyFlags(RF_WasLoaded);
}

FGuid UStreamingLevelSaveLibrary::GetObjectId(const UObject* Object)
{
	if (!IsValid(Object)) return {};
	if (Object->Implements<UStreamingLevelSaveInterface>())
	{
		const FGuid Custom = IStreamingLevelSaveInterface::Execute_GetIdentityGuid(Object);
		if (Custom.IsValid()) return Custom;
	}
	return GetIdentityGuidInternal(Object);
}

FObjectDefaultSaveData UStreamingLevelSaveLibrary::GetObjectDefaultSaveData(UObject* Object)
{
	return FObjectDefaultSaveData(Object);
}

ULevel* UStreamingLevelSaveLibrary::GetAssociateLevelDefault(const AActor* Actor)
{
	if (!Actor) return nullptr;
	if (IsRuntimeObject(Actor) && Actor->GetGameInstance())
	{
		if (const auto* Sub = Actor->GetGameInstance()->GetSubsystem<UStreamingLevelSaveSubsystem>())
			return const_cast<ULevel*>(Sub->GetRuntimeLevel(Actor));
	}
	return Actor->GetLevel();
}

void UStreamingLevelSaveLibrary::InitGuidFromString(FString String, FGuid& Guid)
{
	Guid = FGuid::NewDeterministicGuid(String);
}

FGuid UStreamingLevelSaveLibrary::GetIdentityGuidInternal(const UObject* Object)
{
	if (!IsValid(Object)) return {};
	const UActorComponent* Component = Cast<UActorComponent>(Object);
	const AActor* Actor = Component ? Component->GetOwner() : Cast<AActor>(Object);
	if (!Actor) return {};
	if (IsRuntimeObject(Actor))
		return FGuid::NewDeterministicGuid(Component ? Component->GetPathName(Actor) : Actor->GetName());

	auto* Registry = UWorld::GetSubsystem<UStreamingLevelSaveWorldSubsystem>(Actor->GetWorld());
	const FGuid PlacedId = Registry ? Registry->InstanceGuid(Actor) : FActorInstanceGuid::GetActorInstanceGuid(*Actor);
	if (PlacedId.IsValid())
		return Component ? FGuid::NewDeterministicGuid(PlacedId.ToString() + TEXT("/") + Component->GetPathName(Actor)) : PlacedId;
	return {}; // Never silently use an unstable runtime package as a placed actor ID.
}

FInstancedStruct UStreamingLevelSaveLibrary::GetSaveDataInternal(UObject* Object)
{
	const auto SaveData = GetObjectDefaultSaveData(Object);
	return FInstancedStruct::Make(SaveData);
}

void UStreamingLevelSaveLibrary::LoadSaveDataInternal(UObject* Object, const FInstancedStruct& SaveData)
{
	if (const auto DefaultSaveData = SaveData.GetPtr<FObjectDefaultSaveData>())
	{
		DefaultSaveData->LoadSaveData(Object);
	}

	if (IsValid(Object) && Object->Implements<UStreamingLevelSaveInterface>())
		IStreamingLevelSaveInterface::Execute_PostLoadSaveData(Object);
}

ULevel* UStreamingLevelSaveLibrary::GetAssociateLevelInternal(UObject* Object)
{
	if (const auto Actor = Cast<AActor>(Object))
	{
		return GetAssociateLevelDefault(Actor);
	}

	if (const auto Comp = Cast<UActorComponent>(Object))
	{
		return GetAssociateLevelDefault(Comp->GetOwner());
	}

	return nullptr;
}

FString UStreamingLevelSaveLibrary::GetUniqueNetIdString(const FUniqueNetIdRepl& NetId)
{
	return NetId.ToString();
}

bool UStreamingLevelSaveLibrary::IsDirectoryExistInSaveGame(const FString DirectoryName)
{
	IPlatformFile& PlatformFile = FPlatformFileManager::Get().GetPlatformFile();
	const auto SaveGameFolder = MakeSaveGameFolder(DirectoryName);
	return !SaveGameFolder.IsEmpty() && PlatformFile.DirectoryExists(*SaveGameFolder);
}

bool UStreamingLevelSaveLibrary::DeleteSaveGame(const FString SaveGameName, const UObject* WorldContextObject)
{
	const FString Folder = MakeSaveGameFolder(SaveGameName);
	if (Folder.IsEmpty()) return false;
	if (WorldContextObject)
	{
		const UWorld* World = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull);
		if (!World || World->GetNetMode() == NM_Client) return false;
	}
#if PLATFORM_WINDOWS || PLATFORM_MAC || PLATFORM_LINUX
	FSystemWideCriticalSection Lock(TEXT("StreamingLevelSave-") + FGuid::NewDeterministicGuid(FPaths::ConvertRelativePathToFull(Folder).ToLower()).ToString());
	if (!Lock.IsValid()) return false;
#endif
	auto& Files = FPlatformFileManager::Get().GetPlatformFile();
	return StreamingSaveFiles::Recover(Folder, true) && Files.DirectoryExists(*Folder) && Files.DeleteDirectoryRecursively(*Folder);
}

bool UStreamingLevelSaveLibrary::GetLevelActorData(AActor* Actor, FStreamingLevelActorData& OutData)
{
	OutData = {};
	if (!IsValid(Actor) || IsRuntimeObject(Actor)) return false;
	OutData.ActorGuid = GetObjectId(Actor);
	OutData.LevelName = GetWorldKey(Actor->GetWorld());
	return OutData.IsValid();
}

TSoftObjectPtr<UWorld> UStreamingLevelSaveLibrary::GetProjectDefaultWorld()
{
	return GetDefault<UStreamingLevelSaveSettings>()->DefaultOpenWorldLevel;
}

FString UStreamingLevelSaveLibrary::GetProjectDefaultWorldURL()
{
	return GetProjectDefaultWorld().ToSoftObjectPath().GetLongPackageName();
}
