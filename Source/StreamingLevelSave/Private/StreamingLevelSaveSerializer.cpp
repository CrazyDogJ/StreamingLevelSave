#include "StreamingLevelSaveWorldSubsystem.h"
#include "StreamingLevelSaveLibrary.h"
#include "StreamingLevelSaveSubsystem.h"
#include "Serialization/StructuredArchiveAdapters.h"
#include "UObject/UnrealType.h"

using FRegistry = UStreamingLevelSaveWorldSubsystem;
using FInterface = IStreamingLevelSaveInterface;

namespace
{
	// Use the same archive for snapshots and deltas. In particular, a change back to
	// the CDO value must be written if the authored instance had a different value.
	bool SerializeField(UObject* Object, FProperty* Field, FArchive& Archive)
	{
		FObjectAndNameAsStringProxyArchive Ar(Archive, Archive.IsLoading());
		Ar.ArIsSaveGame = true;
		Ar.ArNoDelta = true;
		Field->SerializeBinProperty(FStructuredArchiveFromArchive(Ar).GetSlot(), Object);
		return !Ar.IsError() && !Archive.IsError();
	}

	bool WriteField(UObject* Object, FProperty* Field, TArray<uint8>& Bytes)
	{
		FMemoryWriter Writer(Bytes, true);
		return SerializeField(Object, Field, Writer);
	}

	void ReadField(UObject* Object, FProperty* Field, const TArray<uint8>& Bytes)
	{
		FMemoryReader Reader(Bytes, true);
		Reader.ArMaxSerializeSize = Bytes.Num();
		if (!SerializeField(Object, Field, Reader) || Reader.Tell() != Reader.TotalSize())
			UE_LOG(LogTemp, Error, TEXT("SLS: invalid field %s.%s"), *Object->GetPathName(), *Field->GetName());
	}

	bool IsCustom(const FInstancedStruct* Data)
	{
		return Data && Data->IsValid() && !Data->GetPtr<FStreamingSaveDelta>();
	}
}

const TArray<TWeakFieldPtr<FProperty>>& FRegistry::Fields(UClass* Class)
{
	if (const auto* Cached = ClassFields.Find(Class)) return *Cached;
	auto& Result = ClassFields.Add(Class);
	for (TFieldIterator<FProperty> It(Class); It; ++It)
	{
		if (!It->HasAnyPropertyFlags(CPF_SaveGame) || It->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated | CPF_EditorOnly)) continue;
		const UClass* Owner = It->GetOwnerClass();
		// AActor::bCanBeDamaged alone would enroll every actor in the world.
		if (!Owner || Owner->GetPackage()->GetName() == TEXT("/Script/Engine")) continue;
		Result.Emplace(*It);
	}
	return Result;
}

bool FRegistry::Participates(UObject* Object)
{
	return IsValid(Object) && (Object->Implements<UStreamingLevelSaveInterface>() || !Fields(Object->GetClass()).IsEmpty());
}

void FRegistry::Snapshot(UObject* Object)
{
	if (Baselines.Contains(Object)) return; // Re-showing the same level must preserve the authored baseline.
	auto& Initial = Baselines.Add(Object);
	for (auto Weak : Fields(Object->GetClass()))
		if (FProperty* Field = Weak.Get()) WriteField(Object, Field, Initial.Add(Field->GetFName()));
}

void FRegistry::PruneSnapshots()
{
	for (auto It = InstanceGuids.CreateIterator(); It; ++It)
		if (!It.Key().IsValid()) It.RemoveCurrent();
	for (auto It = Baselines.CreateIterator(); It; ++It)
		if (!It.Key().IsValid()) It.RemoveCurrent();
}

void FRegistry::RestoreDefaults()
{
	// In-place reload reuses objects. A field missing from the new slot must
	// revert to the instance value we captured before applying any save.
	for (const auto& Pair : Baselines)
	{
		UObject* Object = Pair.Key.Get();
		if (!Object) continue;
		for (auto Weak : Fields(Object->GetClass()))
			if (FProperty* Field = Weak.Get())
				if (const auto* Bytes = Pair.Value.Find(Field->GetFName()))
					ReadField(Object, Field, *Bytes);
	}
}

bool FRegistry::StoreObject(UObject* Object, FInstancedStruct& Out)
{
	Out.Reset();
	if (Object->Implements<UStreamingLevelSaveInterface>())
	{
		Out = FInterface::Execute_GetSaveData(Object);
		if (!IsValid(Object)) return false;
		if (Out.IsValid()) return true;
	}

	FStreamingSaveDelta Delta;
	const auto* Initial = Baselines.Find(Object);
	const auto* Pending = DeferredReferences.Find(Object);
	for (auto Weak : Fields(Object->GetClass()))
	{
		FProperty* Field = Weak.Get();
		if (!Field) return false;
		const FName Name = Field->GetFName();
		const bool bUnresolved = Pending && Pending->ContainsByPredicate([Name](const auto& Link){ return Link.Property == Name; });
		if (!Initial && !bUnresolved && Field->ArrayDim == 1 && Field->Identical_InContainer(Object, Object->GetClass()->GetDefaultObject()))
			continue;
		FStreamingSaveField Value;
		if (!WriteField(Object, Field, Value.Bytes)) return false;
		if (!bUnresolved)
		{
			if (const auto* Base = Initial ? Initial->Find(Name) : nullptr)
			{
				if (*Base == Value.Bytes) continue;
			}
		}
		Value.Name = Name;
		Value.Type = Field->GetCPPType();
		Delta.Properties.Add(MoveTemp(Value));
	}
	if (!Delta.Properties.IsEmpty())
	{
		CaptureReferences(Object, Delta.References);
		Delta.References.RemoveAll([&](const auto& Link) {
			return !Delta.Properties.ContainsByPredicate([&](const auto& Value) { return Value.Name == Link.Property; });
		});
		Out.InitializeAs<FStreamingSaveDelta>(MoveTemp(Delta));
	}
	return true;
}

void FRegistry::RestoreObject(UObject* Object, const FInstancedStruct* Data)
{
	const bool bInterface = Object->Implements<UStreamingLevelSaveInterface>();
	if (IsCustom(Data))
	{
		if (bInterface) FInterface::Execute_LoadSaveData(Object, *Data);
		else UE_LOG(LogTemp, Error, TEXT("SLS: custom payload without handler on %s"), *Object->GetPathName());
		return;
	}
	if (const auto* Delta = Data ? Data->GetPtr<FStreamingSaveDelta>() : nullptr)
	{
		for (const auto& Value : Delta->Properties)
		{
			FProperty* Field = Object->GetClass()->FindPropertyByName(Value.Name);
			if (Field && Field->HasAnyPropertyFlags(CPF_SaveGame) && Field->GetCPPType() == Value.Type)
				ReadField(Object, Field, Value.Bytes);
		}
		RestoreReferences(Object, Delta->References);
	}
	if (bInterface) FInterface::Execute_PostLoadSaveData(Object);
}

bool FRegistry::StoreComponents(AActor* Actor, TMap<FGuid, FInstancedStruct>& Out)
{
	TInlineComponentArray<UActorComponent*> Components(Actor);
	for (auto* Component : Components)
	{
		if (!Participates(Component)) continue;
		const FGuid Id = UStreamingLevelSaveLibrary::GetObjectId(Component);
		FInstancedStruct Value;
		if (!Id.IsValid() || Out.Contains(Id))
		{
			UE_LOG(LogTemp, Error, TEXT("SLS: invalid or duplicate component key on %s"), *Component->GetPathName());
			return false;
		}
		if (!StoreObject(Component, Value)) return false;
		if (Value.IsValid()) Out.Add(Id, MoveTemp(Value));
	}
	return true;
}

void FRegistry::RestoreComponents(AActor* Actor, const TMap<FGuid, FInstancedStruct>& Data)
{
	TInlineComponentArray<UActorComponent*> Components(Actor);
	for (auto* Component : Components)
	{
		if (!IsValid(Actor)) break;
		if (Participates(Component))
			RestoreObject(Component, Data.Find(UStreamingLevelSaveLibrary::GetObjectId(Component)));
	}
}

bool FRegistry::IsPlacedActor(const AActor* Actor) const
{
	return IsValid(Actor) && Actor->GetWorld() == GetWorld() && !Actor->IsTemplate() &&
		!UStreamingLevelSaveLibrary::IsRuntimeObject(Actor) && !Actor->IsActorBeingDestroyed();
}

void FRegistry::PreparePlaced(ULevel* Level)
{
	if (Prepared.Contains(Level)) return;
	Prepared.Add(Level);
	for (AActor* Actor : TArray(Level->Actors))
	{
		if (!IsPlacedActor(Actor)) continue;
		const bool bSaveActor = Participates(Actor);
		TInlineComponentArray<UActorComponent*> Components(Actor);
		if (!bSaveActor && !Components.ContainsByPredicate([this](auto* C){ return Participates(C); })) continue;
		InstanceGuid(Actor); // cache before component registration, also for custom IDs
		const FGuid Id = UStreamingLevelSaveLibrary::GetObjectId(Actor);
		if (!Id.IsValid() || (PlacedActors.FindRef(Id).IsValid() && PlacedActors.FindRef(Id) != Actor))
		{
			UE_LOG(LogTemp, Error, TEXT("SLS: missing or duplicate placed ID %s on %s"), *Id.ToString(), *Actor->GetPathName());
			Session()->DamagedCells.Add(WorldKey);
			continue;
		}
		if (Placed.DestroyedActors.Contains(Id)) { Actor->Destroy(true); continue; }
		Prepared.FindChecked(Level).Add(Actor);
		PlacedActors.Add(Id, Actor);
		PlacedIds.Add(Actor, Id);
		if (bSaveActor) Snapshot(Actor);
		for (auto* Component : Components) if (Participates(Component)) Snapshot(Component);
		if (const auto* Record = Placed.SaveDatas.Find(Id); Record && IsCustom(&Record->Actor) && Actor->Implements<UStreamingLevelSaveInterface>())
			FInterface::Execute_PrepareForStreamingRestore(Actor, Record->Actor);
	}
}

void FRegistry::RestorePlaced(ULevel* Level)
{
	for (const auto& Weak : Prepared.FindChecked(Level))
	{
		AActor* Actor = Weak.Get();
		if (!Actor) continue;
		const FGuid Id = PlacedIds.FindRef(Actor);
		if (!Id.IsValid()) continue;
		const auto* Record = Placed.SaveDatas.Find(Id);
		static const FStreamingPlacedRecord Empty;
		if (!Record) Record = &Empty;
		RestoreComponents(Actor, Record->Components);
		if (IsValid(Actor) && Participates(Actor)) RestoreObject(Actor, &Record->Actor);
	}
}

bool FRegistry::SavePlaced(const ULevel* Level)
{
	for (const auto& Weak : Prepared.FindChecked(Level))
	{
		AActor* Actor = Weak.Get();
		if (!Actor) continue;
		const FGuid Id = PlacedIds.FindRef(Actor);
		if (!Id.IsValid() || Placed.DestroyedActors.Contains(Id)) continue;
		FStreamingPlacedRecord Record;
		if (Participates(Actor) && !StoreObject(Actor, Record.Actor)) return false;
		if (!StoreComponents(Actor, Record.Components)) return false;
		if (Record.Actor.IsValid() || !Record.Components.IsEmpty()) Placed.SaveDatas.Add(Id, MoveTemp(Record));
		else Placed.SaveDatas.Remove(Id);
	}
	return true;
}
