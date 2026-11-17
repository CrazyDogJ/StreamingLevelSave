#if WITH_DEV_AUTOMATION_TESTS

#include "StreamingLevelSaveFiles.h"
#include "StreamingLevelSaveLibrary.h"
#include "StreamingLevelSaveSequence.h"
#include "StreamingLevelSaveSubsystem.h"
#include "Engine/GameInstance.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingSaveArchiveTest, "StreamingLevelSave.Archive", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FStreamingSaveArchiveTest::RunTest(const FString&)
{
	const FString Dir = FPaths::AutomationTransientDir() / FGuid::NewGuid().ToString();
	IFileManager::Get().MakeDirectory(*Dir, true);
	ON_SCOPE_EXIT { IFileManager::Get().DeleteDirectory(*Dir, false, true); };
	const FString Path = Dir / TEXT("cell.sav");
	const FGuid Id = FGuid::NewGuid();
	FStreamingLevelSaveData Input;
	Input.DestroyedActors.Add(Id);
	auto& Runtime = Input.RuntimeActorsSaveDatas.AddDefaulted_GetRef();
	Runtime.InstanceId = FGuid::NewGuid();
	Runtime.ActorClass = AActor::StaticClass();
	Runtime.ActorVelocity = FVector(1, 2, 3);
	TestTrue(TEXT("write cell"), StreamingSaveFiles::WriteCell(Path, Input));
	FStreamingLevelSaveData Read;
	if (!TestTrue(TEXT("read cell"), StreamingSaveFiles::ReadCell(Path, Read))) return false;
	TestTrue(TEXT("persistent identity"), Read.DestroyedActors.Contains(Id));
	if (!TestEqual(TEXT("one runtime record"), Read.RuntimeActorsSaveDatas.Num(), 1)) return false;
	TestEqual(TEXT("runtime identity"), Read.RuntimeActorsSaveDatas[0].InstanceId, Runtime.InstanceId);
	TestEqual(TEXT("velocity"), Read.RuntimeActorsSaveDatas[0].ActorVelocity, Runtime.ActorVelocity);
	const FString Backup = Dir / TEXT(".sls-prev-cell.sav");
	TestTrue(TEXT("simulate interruption before replacement"), FPlatformFileManager::Get().GetPlatformFile().MoveFile(*Backup, *Path));
	TestTrue(TEXT("previous cell recovered"), StreamingSaveFiles::ReadCell(Path, Read));
	TArray<uint8> Bytes;
	FFileHelper::LoadFileToArray(Bytes, *Path);
	Bytes.Last() ^= 1;
	FFileHelper::SaveArrayToFile(Bytes, *Path);
	TestFalse(TEXT("reject corrupted payload"), StreamingSaveFiles::ReadCell(Path, Read));
	TestTrue(TEXT("failed read preserves output"), Read.DestroyedActors.Contains(Id));
	TestTrue(TEXT("reject unsafe slot"), UStreamingLevelSaveLibrary::MakeSaveGameFolder(TEXT("../slot")).IsEmpty());
	TestTrue(TEXT("reject unsafe nested file"), StreamingSaveFiles::SlotFile(TEXT("slot"), TEXT("a/../b")).IsEmpty());

	FStreamingLevelSaveLegacyData Old;
	Old.DestroyedActors.Add(Id);
	Old.SaveDatas.Add(Id, FInstancedStruct::Make(FObjectDefaultSaveData()));
	TArray<uint8> OldBytes;
	FMemoryWriter Writer(OldBytes, true);
	FObjectAndNameAsStringProxyArchive Proxy(Writer, false);
	FStreamingLevelSaveLegacyData::StaticStruct()->SerializeBin(Proxy, &Old);
	FFileHelper::SaveArrayToFile(OldBytes, *Path);
	TestTrue(TEXT("legacy positional archive"), StreamingSaveFiles::ReadCell(Path, Read));
	TestTrue(TEXT("legacy payload"), Read.SaveDatas.Contains(Id));

	FString Fixtures;
	if (FParse::Value(FCommandLine::Get(), TEXT("StreamingSaveFixtures="), Fixtures))
	{
		TArray<FString> Names;
		IFileManager::Get().FindFiles(Names, *Fixtures, TEXT("sav"));
		TestTrue(TEXT("real fixtures supplied"), !Names.IsEmpty());
		for (const FString& Name : Names)
		{
			if (!TestEqual(Name, IFileManager::Get().Copy(*Path, *(Fixtures / Name)), uint32(COPY_OK))) continue;
			TestTrue(Name, StreamingSaveFiles::ReadCell(Path, Read));
		}
		AddInfo(FString::Printf(TEXT("Checked %d historical cell files"), Names.Num()));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingSaveOperationTest, "StreamingLevelSave.Operations", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FStreamingSaveOperationTest::RunTest(const FString&)
{
	UGameInstance* Game = NewObject<UGameInstance>(GEngine);
	Game->InitializeStandalone();
	UWorld* World = Game->GetWorld();
	const FString Slot = TEXT("StreamingSaveTest_") + FGuid::NewGuid().ToString();
	ON_SCOPE_EXIT
	{
		Game->Shutdown();
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
		UStreamingLevelSaveLibrary::DeleteSaveGame(Slot);
	};
	auto* Sub = Game->GetSubsystem<UStreamingLevelSaveSubsystem>();
	if (!TestNotNull(TEXT("subsystem"), Sub)) return false;
	Sub->SaveLoadSequence = NewObject<UStreamingLevelSaveSequence>(Sub);
	Sub->SaveLoadSequence->SetSubsystem(Sub);
	FCoreUObjectDelegates::PostLoadMapWithWorld.Broadcast(World);
	auto* Actor = World->SpawnActor<AActor>();
	auto* Component = NewObject<UStreamingLevelSaveComponent>(Actor);
	Actor->AddInstanceComponent(Component);
	Component->RegisterComponent();
	Sub->RegisterRuntimeComponent(Component);
	auto* Duplicate = NewObject<UStreamingLevelSaveComponent>(Actor);
	Actor->AddInstanceComponent(Duplicate);
	Duplicate->RegisterComponent();
	Sub->RegisterRuntimeComponent(Duplicate);
	Sub->BeginSaveLoadSequence(Slot, true, false, false);
	auto* First = Sub->SaveLoadSequence;
	if (!TestTrue(TEXT("server operation started"), Sub->IsSaving())) return false;
	TestTrue(TEXT("stage hides partial saves"), !UStreamingLevelSaveLibrary::IsDirectoryExistInSaveGame(Slot));
	First->DeleteCurrentSaveFiles();
	First->SequenceFinish();
	const FString Folder = UStreamingLevelSaveLibrary::MakeSaveGameFolder(Slot);
	const FString Path = Folder / TEXT("Levels") / (UStreamingLevelSaveLibrary::GetLevelName(World->PersistentLevel) + TEXT(".sav"));
	FStreamingLevelSaveData Data;
	if (!TestTrue(TEXT("levels survived blueprint cleanup"), StreamingSaveFiles::ReadCell(Path, Data))) return false;
	TestEqual(TEXT("one runtime owner in ordinary map"), Data.RuntimeActorsSaveDatas.Num(), 1);
	Sub->BeginSaveLoadSequence(Slot, true, false, false);
	First->SequenceFinish();
	TestTrue(TEXT("stale completion ignored"), Sub->IsSaving());
	Sub->SaveLoadSequence->SequenceFailed();
	TestTrue(TEXT("abort preserves old slot"), StreamingSaveFiles::ReadCell(Path, Data));
	Sub->BeginSaveLoadSequence(Slot + TEXT("_missing"), false, false, false);
	TestFalse(TEXT("invalid load ended"), Sub->IsLoading());
	TestEqual(TEXT("old slot retained"), Sub->GetCurrentSaveSlotName(), Slot);
	Sub->BeginSaveLoadSequence(Slot, false, false, false);
	if (!TestTrue(TEXT("valid load started"), Sub->IsLoading())) return false;
	Sub->SaveLoadSequence->SequenceFinish();
	if (!Data.RuntimeActorsSaveDatas.IsEmpty())
	{
		AActor* Replacement = Sub->FindSavedActor(Data.RuntimeActorsSaveDatas[0].InstanceId);
		TestTrue(TEXT("in-place load reuses identity"), IsValid(Replacement) && Replacement != Actor);
		TestTrue(TEXT("dynamic marker restored"), Replacement && Replacement->FindComponentByClass<UStreamingLevelSaveComponent>());
	}
	Sub->BeginSaveLoadSequence(Slot, true, false, false);
	TestTrue(TEXT("in-place load releases operation"), Sub->IsSaving());
	Sub->SaveLoadSequence->SequenceFailed();
	if (!Data.RuntimeActorsSaveDatas.IsEmpty())
	{
		const FGuid RuntimeId = Data.RuntimeActorsSaveDatas[0].InstanceId;
		const FString Blocked = Sub->SessionDirectory / (UStreamingLevelSaveLibrary::GetLevelName(World->PersistentLevel) + TEXT(".sav.writing"));
		IFileManager::Get().MakeDirectory(*Blocked, true);
		AddExpectedError(TEXT("StreamingLevelSave: could not commit cell"), EAutomationExpectedErrorFlags::Contains, 1);
		Sub->PreLevelRemovedFromWorld(World->PersistentLevel, World);
		TestTrue(TEXT("failed write keeps the runtime actor alive"), IsValid(Sub->FindSavedActor(RuntimeId)));
		TestFalse(TEXT("failed write retains a retryable snapshot"), Sub->DirtyCells.IsEmpty());
		IFileManager::Get().DeleteDirectory(*Blocked);
		Sub->StartLevel(World->PersistentLevel, World);
		Sub->BeginSaveLoadSequence(Slot, true, false, false);
		if (TestTrue(TEXT("retry after write failure"), Sub->IsSaving())) Sub->SaveLoadSequence->SequenceFinish();
		TestTrue(TEXT("retry clears pending snapshot"), Sub->DirtyCells.IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FStreamingSaveSpatialTest, "StreamingLevelSave.SpatialOwnership", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FStreamingSaveSpatialTest::RunTest(const FString&)
{
	UGameInstance* Game = NewObject<UGameInstance>(GEngine);
	Game->InitializeStandalone();
	UWorld* World = Game->GetWorld();
	auto* Sub = Game->GetSubsystem<UStreamingLevelSaveSubsystem>();
	ON_SCOPE_EXIT
	{
		Sub->SpatialCells.Reset();
		Game->Shutdown();
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};
	auto* Actor = World->SpawnActor<AActor>();
	auto* Root = NewObject<USceneComponent>(Actor);
	Actor->SetRootComponent(Root);
	Root->RegisterComponent();
	auto* Marker = NewObject<UStreamingLevelSaveComponent>(Actor);
	Actor->AddInstanceComponent(Marker);
	Marker->bTickCheckCell = true;
	Sub->RegisterRuntimeComponent(Marker);
	auto MakeCell = [&](const TCHAR* Name, const FVector& Min, const FVector& Max)
	{
		auto* Level = NewObject<ULevel>(World);
		Level->OwningWorld = World;
		auto& Cell = Sub->SpatialCells.Add(Level);
		Cell.Key = Name;
		Cell.Grid = TEXT("Ground");
		Cell.Bounds = FBox(Min, Max);
		Cell.bIs2D = false;
		return Level;
	};
	auto* A = MakeCell(TEXT("A"), FVector(0,0,0), FVector(100,100,100));
	auto* B = MakeCell(TEXT("B"), FVector(100,0,0), FVector(200,100,100));
	auto* Upper = MakeCell(TEXT("Upper"), FVector(0,0,100), FVector(100,100,200));
	auto* Layer = MakeCell(TEXT("Layer"), FVector(0,0,0), FVector(100,100,100));
	Sub->SpatialCells.FindChecked(Layer).Layers.Add(TEXT("Night"));
	Actor->SetActorLocation(FVector(50, 50, 50));
	Root->ComponentVelocity = FVector(120,0,0);
	Sub->Tick(0.01f);
	TestTrue(TEXT("deterministic overlapping cells"), Sub->Locations.FindChecked(Actor).Level.Get() == A);
	TestEqual(TEXT("tracking preserves velocity"), Root->ComponentVelocity, FVector(120,0,0));
	Marker->PreferredDataLayer = TEXT("Night");
	TestTrue(TEXT("explicit layer"), Sub->GetRuntimeLevel(Actor) == Layer);
	Marker->PreferredDataLayer = NAME_None;
	Actor->SetActorLocation(FVector(100, 50, 50));
	Root->ComponentVelocity = FVector::ZeroVector;
	Sub->Tick(0.01f);
	TestTrue(TEXT("zero-velocity teleport onto shared edge"), Sub->Locations.FindChecked(Actor).Level.Get() == B);
	Actor->SetActorLocation(FVector(50,50,100));
	TestTrue(TEXT("vertical boundary"), Sub->GetRuntimeLevel(Actor) == Upper);
	Actor->SetActorLocation(FVector(50,50,250));
	TestTrue(TEXT("outside all 3D cells"), Sub->GetRuntimeLevel(Actor) == World->PersistentLevel);
	return true;
}

#endif
