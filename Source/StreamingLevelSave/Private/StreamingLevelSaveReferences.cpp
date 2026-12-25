#include "StreamingLevelSaveInterface.h"
#include "StreamingLevelSaveWorldSubsystem.h"
#include "StreamingLevelSaveLibrary.h"
#include "UObject/UnrealType.h"

namespace
{
	AActor* OwningActor(UObject* Object)
	{
		if (!IsValid(Object)) return nullptr;
		return Object->IsA<AActor>() ? Cast<AActor>(Object) : Object->GetTypedOuter<AActor>();
	}
	UStreamingLevelSaveWorldSubsystem* SaveSystem(UObject* Object)
	{
		const AActor* Owner = OwningActor(Object);
		return Owner ? UWorld::GetSubsystem<UStreamingLevelSaveWorldSubsystem>(Owner->GetWorld()) : nullptr;
	}
	void* ReferenceAddress(UObject* Source, const FStreamingSavedReference& Link, FObjectProperty*& Property)
	{
		const auto* Field = Source->GetClass()->FindPropertyByName(Link.Property);
		if (!Field || !Field->HasAnyPropertyFlags(CPF_SaveGame) || Link.Index < 0) return nullptr;
		if (const auto* Array = CastField<FArrayProperty>(Field))
		{
			Property = CastField<FObjectProperty>(Array->Inner);
			FScriptArrayHelper Items(Array, Array->ContainerPtrToValuePtr<void>(Source));
			return Property && Items.IsValidIndex(Link.Index) ? Items.GetRawPtr(Link.Index) : nullptr;
		}
		Property = CastField<FObjectProperty>(const_cast<FProperty*>(Field));
		return Property && Link.Index < Field->ArrayDim ? Field->ContainerPtrToValuePtr<void>(Source, Link.Index) : nullptr;
	}
}

FObjectDefaultSaveData::FObjectDefaultSaveData(UObject* Object)
{
	if (!IsValid(Object)) return;
	FMemoryWriter Writer(Data, true);
	FObjectAndNameAsStringProxyArchive Ar(Writer, false);
	Ar.ArIsSaveGame = true;
	Ar.ArNoDelta = true;
	Object->Serialize(Ar);
	if (auto* Sub = SaveSystem(Object)) Sub->CaptureReferences(Object, References);
}

void FObjectDefaultSaveData::LoadSaveData(UObject* Object) const
{
	if (!IsValid(Object) || Data.IsEmpty()) return;
	FMemoryReader Reader(Data, true);
	FObjectAndNameAsStringProxyArchive Ar(Reader, true);
	Ar.ArIsSaveGame = true;
	Object->Serialize(Ar);
	if (!Reader.IsError() && !Ar.IsError())
		if (auto* Sub = SaveSystem(Object)) Sub->RestoreReferences(Object, References);
}

FGuid UStreamingLevelSaveWorldSubsystem::GetSavedActorId(AActor* Actor) const
{
	if (!IsValid(Actor)) return {};
	if (const auto* Runtime = ActorIds.Find(Actor)) return *Runtime;
	if (const auto* Id = PlacedIds.Find(Actor)) return *Id;
	return {}; // Only enrolled objects have a resolvable persistence ID.
}

AActor* UStreamingLevelSaveWorldSubsystem::FindSavedActor(FGuid Id) const
{
	if (const auto* Actor = LiveActors.Find(Id)) return Actor->Get();
	return PlacedActors.FindRef(Id).Get();
}

void UStreamingLevelSaveWorldSubsystem::CaptureReferences(UObject* Source, TArray<FStreamingSavedReference>& Result) const
{
	for (TFieldIterator<FProperty> It(Source->GetClass()); It; ++It)
	{
		FProperty* Field = *It;
		if (!Field->HasAnyPropertyFlags(CPF_SaveGame)) continue;
		auto* Array = CastField<FArrayProperty>(Field);
		if (!CastField<FObjectProperty>(Array ? Array->Inner : Field)) continue;
		const int32 Num = Array ? FScriptArrayHelper(Array, Array->ContainerPtrToValuePtr<void>(Source)).Num() : Field->ArrayDim;
		for (int32 Index = 0; Index < Num; ++Index)
		{
			FStreamingSavedReference Link;
			Link.Property = Field->GetFName();
			Link.Index = Index;
			FObjectProperty* Property = nullptr;
			void* Address = ReferenceAddress(Source, Link, Property);
			UObject* Target = Address ? Property->GetObjectPropertyValue(Address) : nullptr;
			AActor* Actor = OwningActor(Target);
			Link.Target = GetSavedActorId(Actor);
			if (Link.Target.IsValid())
			{
				if (Target != Actor) Link.Subobject = Target->GetPathName(Actor);
				Result.Add(MoveTemp(Link));
			}
			else if (!Target)
			{
				// Saving the source again while its target cell is absent must retain the link.
				if (const auto* Pending = DeferredReferences.Find(Source))
					if (const auto* Old = Pending->FindByPredicate([&](const auto& Other){ return Other.Property == Link.Property && Other.Index == Index; }))
						Result.Add(*Old);
			}
		}
	}
}

void UStreamingLevelSaveWorldSubsystem::RestoreReferences(UObject* Source, const TArray<FStreamingSavedReference>& Links)
{
	DeferredReferences.Remove(Source);
	for (const auto& Link : Links)
	{
		FObjectProperty* Property = nullptr;
		if (void* Address = ReferenceAddress(Source, Link, Property))
		{
			AActor* Target = FindSavedActor(Link.Target);
			UObject* Value = Target && !Link.Subobject.IsEmpty() ? StaticFindObject(UObject::StaticClass(), Target, *Link.Subobject) : Target;
			if (Value && !Value->IsA(Property->PropertyClass)) Value = nullptr;
			Property->SetObjectPropertyValue(Address, Value);
			if (!Value) DeferredReferences.FindOrAdd(Source).Add(Link);
		}
	}
}

void UStreamingLevelSaveWorldSubsystem::ResolveDeferredReferences()
{
	for (auto It = DeferredReferences.CreateIterator(); It; ++It)
	{
		UObject* Source = It.Key().Get();
		if (!Source) { It.RemoveCurrent(); continue; }
		It.Value().RemoveAll([&](const FStreamingSavedReference& Link)
		{
			FObjectProperty* Property = nullptr;
			void* Address = ReferenceAddress(Source, Link, Property);
			if (!Address || Property->GetObjectPropertyValue(Address)) return true;
			AActor* Target = FindSavedActor(Link.Target);
			UObject* Value = Target && !Link.Subobject.IsEmpty() ? StaticFindObject(UObject::StaticClass(), Target, *Link.Subobject) : Target;
			if (!Value || !Value->IsA(Property->PropertyClass)) return false;
			Property->SetObjectPropertyValue(Address, Value);
			return true;
		});
		if (It.Value().IsEmpty()) It.RemoveCurrent();
	}
}
