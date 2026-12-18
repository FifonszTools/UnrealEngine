// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelNessBindings.h"

#include "Misc/AssertionMacros.h"
#include "NessLoad.h"
#include "NessRead.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelLoadedNodes.h"
#include "Templates/TypeCompatibleBytes.h"
#include "Templates/UnrealTemplate.h"
#include "VerseCodeModelNessRuntime.h"

namespace UE::VerseCodeModel::Serialization::Private
{

static FSaveState& GetSaving()
{
	FSaveState* Saving = GetRuntime().Saving;
	checkf(Saving != nullptr, TEXT("An object is given an id only while a class or a module is saved."));
	return *Saving;
}

static FLoadState& GetLoading()
{
	FLoadState* Loading = GetRuntime().Loading;
	checkf(Loading != nullptr, TEXT("An object is found by its id only while a saved class is loaded."));
	return *Loading;
}

/** The id of Object in the save under way: its rank among those of its kind, in the order the save meets them. */
template <typename ObjectType>
static int32 IndexObject(TMap<const ObjectType*, int32>& Ids, const ObjectType& Object)
{
	if (const int32* Id = Ids.Find(&Object))
	{
		return *Id;
	}
	return Ids.Add(&Object, Ids.Num());
}

int32 FAccess::AddField(const TSharedRef<FVerseCodeModelField>& Object)
{
	FSaveState& Saving = GetSaving();
	return IndexObject(Saving.FieldIds, Object.Get());
}

int32 FAccess::AddFunction(const TSharedRef<FVerseCodeModelFunction>& Object)
{
	FSaveState& Saving = GetSaving();
	return IndexObject(Saving.FunctionIds, Object.Get());
}

int32 FAccess::AddBlockClause(const TSharedRef<FVerseCodeModelBlockClause>& Object)
{
	FSaveState& Saving = GetSaving();
	return IndexObject(Saving.BlockClauseIds, Object.Get());
}

int32 FAccess::AddValue(const TSharedRef<FVerseCodeModelValue>& Object)
{
	FSaveState& Saving = GetSaving();
	return IndexObject(Saving.ValueIds, Object.Get());
}

int32 FAccess::AddConstValue(const TSharedRef<const FVerseCodeModelValue>& Object)
{
	FSaveState& Saving = GetSaving();
	const int32 MetNum = Saving.ConstValueIds.Num();
	const int32 Id = IndexObject(Saving.ConstValueIds, Object.Get());
	if (Id == MetNum)
	{
		Saving.ConstValues.Add(Object);
	}
	return Id;
}

TSharedRef<FVerseCodeModelField> FAccess::FindField(int32 Id, FName Name, UE::Core::FVersePath VersePath, const TSharedRef<FVerseCodeModelValue>& Value)
{
	FLoadState& Loading = GetLoading();
	if (const TSharedRef<FVerseCodeModelField>* Field = Loading.Fields.Find(Id))
	{
		return *Field;
	}
	check(Loading.Owner != nullptr);
	return Loading.Fields.Add(Id, UE::VerseCodeModel::LoadedNodes::MakeField(*Loading.Owner, Name, MoveTemp(VersePath), Value));
}

TSharedRef<FVerseCodeModelFunction> FAccess::FindFunction(int32 Id, FName Name, UE::Core::FVersePath VersePath)
{
	FLoadState& Loading = GetLoading();
	if (const TSharedRef<FVerseCodeModelFunction>* Function = Loading.Functions.Find(Id))
	{
		return *Function;
	}
	check(Loading.Owner != nullptr);
	return Loading.Functions.Add(Id, UE::VerseCodeModel::LoadedNodes::MakeFunction(*Loading.Owner, Name, MoveTemp(VersePath)));
}

TSharedRef<FVerseCodeModelBlockClause> FAccess::FindBlockClause(int32 Id, FString BodyText, int32 SourceIndex)
{
	FLoadState& Loading = GetLoading();
	if (const TSharedRef<FVerseCodeModelBlockClause>* BlockClause = Loading.BlockClauses.Find(Id))
	{
		return *BlockClause;
	}
	const FVerseCodeModelClass* const OwnerClass = CastNode<FVerseCodeModelClass>(Loading.Owner);
	checkf(OwnerClass != nullptr, TEXT("Only a class holds block clauses."));
	return Loading.BlockClauses.Add(Id, UE::VerseCodeModel::LoadedNodes::MakeBlockClause(*OwnerClass, MoveTemp(BodyText), SourceIndex));
}

TSharedRef<FVerseCodeModelValue> FAccess::FindValue(int32 Id)
{
	const TSharedRef<FVerseCodeModelValue>* Value = GetLoading().Values.Find(Id);
	checkf(Value != nullptr, TEXT("Value %d is not made yet."), Id);
	return *Value;
}

TSharedRef<const FVerseCodeModelValue> FAccess::FindConstValue(int32 Id)
{
	FLoadState& Loading = GetLoading();
	checkf(Loading.ConstValues.IsValidIndex(Id), TEXT("Value %d is not among the constant values this class was saved with."), Id);
	if (!Loading.ConstValues[Id].Value.IsValid())
	{
		// Read where it is first named: a constant value may itself name one saved after it.
		checkf(!Loading.ConstValues[Id].bLoading, TEXT("Constant value %d names itself."), Id);
		Loading.ConstValues[Id].bLoading = true;
		TTypeCompatibleBytes<TSharedRef<FVerseCodeModelValue>> Loaded;
		Ness::ConstructAndLoadStruct(Loaded.GetTypedPtr(), Ness::FByteReader(Loading.ConstValues[Id].Members), Loading.ConstValues[Id].SchemaId, *Loading.Plans);
		Loading.ConstValues[Id].Value = *Loaded.GetTypedPtr();
		Loaded.GetTypedPtr()->~TSharedRef<FVerseCodeModelValue>();
		Loading.ConstValues[Id].bLoading = false;
	}
	return Loading.ConstValues[Id].Value.ToSharedRef();
}

struct FConcreteValue
{
	Ness::FBindId BindId;

	void* Object = nullptr;
};

template <typename ValueClass>
static bool TryResolveConcrete(FVerseCodeModelValue& Value, FConcreteValue& OutConcrete)
{
	if (ValueClass* Object = CastNode<ValueClass>(&Value))
	{
		OutConcrete = { Ness::GetStructId<FRuntimeIds, ValueClass>(), Object };
		return true;
	}
	return false;
}

template <typename... ValueClasses>
static FConcreteValue ResolveConcreteAs(FVerseCodeModelValue& Value)
{
	static_assert(sizeof...(ValueClasses) == VerseCodeModelValueKindNum, "Every value kind needs its class resolved here.");

	FConcreteValue Concrete;
	const bool bResolved = (TryResolveConcrete<ValueClasses>(Value, Concrete) || ...);
	checkf(bResolved, TEXT("A value of a kind with no binding."));
	return Concrete;
}

static FConcreteValue ResolveConcrete(FVerseCodeModelValue& Value)
{
	return ResolveConcreteAs<
		FVerseCodeModelLogicValue, FVerseCodeModelIntValue, FVerseCodeModelFloatValue, FVerseCodeModelRationalValue, FVerseCodeModelStringValue, FVerseCodeModelChar8Value, FVerseCodeModelChar32Value,
		FVerseCodeModelArchetypeValue, FVerseCodeModelArrayValue, FVerseCodeModelOptionValue, FVerseCodeModelTupleValue, FVerseCodeModelMapValue, FVerseCodeModelAssetValue, FVerseCodeModelReferenceValue, FVerseCodeModelExpressionValue, FVerseCodeModelUnsupportedValue,
		FVerseCodeModelUnknownDefaultValue>(Value);
}

void FNameBinding::Save(Ness::FMemberBuilder& Dst, const FName& Src, const FName* Default, const Ness::FSaveContext& Ctx) const
{
	Dst.Add(MemberIds[0], Text.SaveMember(Src.ToString(), Ctx));
}

void FNameBinding::Load(FName& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	Ness::FMemberLoader Members(Src);
	FString Loaded;
	Text.LoadMember(Loaded, Members);
	ConstructOrAssign(Dst, FName(*Loaded), Method);
}

void FVersePathBinding::Save(
	Ness::FMemberBuilder& Dst,
	const UE::Core::FVersePath& Src,
	const UE::Core::FVersePath* Default,
	const Ness::FSaveContext& Ctx) const
{
	Dst.Add(MemberIds[0], Text.SaveMember(Src.ToString(), Ctx));
}

void FVersePathBinding::Load(UE::Core::FVersePath& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	Ness::FMemberLoader Members(Src);
	FString Loaded;
	Text.LoadMember(Loaded, Members);

	// An unset path saves as empty text, which TryMake refuses.
	UE::Core::FVersePath Path;
	if (!Loaded.IsEmpty())
	{
		verify(UE::Core::FVersePath::TryMake(Path, MoveTemp(Loaded)));
	}
	ConstructOrAssign(Dst, MoveTemp(Path), Method);
}

void FValueMembers::Save(Ness::FMemberBuilder& Dst, const TSharedRef<FVerseCodeModelValue>& Value, const Ness::FSaveContext& Ctx) const
{
	Dst.Add(MemberIds[0], FAccess::AddValue(Value));
	Dst.AddStruct(MemberIds[1], BaseId.BindId, Ness::SaveStruct(&Value.Get(), BaseId.BindId, Ctx));

	const FConcreteValue Concrete = ResolveConcrete(Value.Get());
	Dst.AddStruct(MemberIds[2], Concrete.BindId, Ness::SaveStruct(Concrete.Object, Concrete.BindId, Ctx));
}

TSharedRef<FVerseCodeModelValue> FValueMembers::Load(int32 Id, Ness::FMemberLoader& Members)
{
	const Ness::FStructLoadView Base = Members.GrabStruct();
	const Ness::FStructLoadView Contents = Members.GrabStruct();

	if (FLoadState& Loading = GetLoading(); !Loading.Values.Contains(Id))
	{
		FValueConstruction Construction;
		{
			// The declared type is the second member the base class saves.
			Ness::FMemberLoader BaseMembers(Base);
			(void)BaseMembers.GrabStruct();
			Ness::LoadStruct(&Construction.DeclaredType, BaseMembers.GrabStruct());
		}
		{
			// Trap: Dst is not storage for the value here. The binding of the value's class makes the value through
			// Make and leaves it in Construction, which it reaches through FLoadState::ValueConstruction, and never touches Dst.
			TGuardValue<FValueConstruction*> ConstructionScope(Loading.ValueConstruction, &Construction);
			Ness::ConstructAndLoadStruct(&Construction, Contents);
		}
		checkf(Construction.Made.IsValid(), TEXT("The binding of a value's class made no value."));

		const TSharedRef<FVerseCodeModelValue> Made = Construction.Made.ToSharedRef();
		Ness::LoadStruct(&Made.Get(), Base);
		return Loading.Values.Add(Id, Made);
	}

	const TSharedRef<FVerseCodeModelValue> Value = FAccess::FindValue(Id);
	Ness::LoadStruct(&Value.Get(), Base);
	Ness::LoadStruct(ResolveConcrete(Value.Get()).Object, Contents);
	return Value;
}

void FValueRefBinding::Save(
	Ness::FMemberBuilder& Dst,
	const TSharedRef<FVerseCodeModelValue>& Src,
	const TSharedRef<FVerseCodeModelValue>* Default,
	const Ness::FSaveContext& Ctx) const
{
	FValueMembers::Save(Dst, Src, Ctx);
}

void FValueRefBinding::Load(TSharedRef<FVerseCodeModelValue>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	ConstructOrAssign(Dst, LoadValue(Src), Method);
}

TSharedRef<FVerseCodeModelValue> FValueRefBinding::LoadValue(Ness::FStructLoadView Src)
{
	Ness::FMemberLoader Members(Src);
	const int32 Id = Members.GrabLeaf().AsS32();
	return FValueMembers::Load(Id, Members);
}

void FValuePtrBinding::Save(
	Ness::FMemberBuilder& Dst,
	const TSharedPtr<FVerseCodeModelValue>& Src,
	const TSharedPtr<FVerseCodeModelValue>* Default,
	const Ness::FSaveContext& Ctx) const
{
	if (Src.IsValid())
	{
		FValueMembers::Save(Dst, Src.ToSharedRef(), Ctx);
	}
	else
	{
		Dst.Add(MemberIds[0], int32(INDEX_NONE));
	}
}

void FValuePtrBinding::Load(TSharedPtr<FVerseCodeModelValue>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	Ness::FMemberLoader Members(Src);
	const int32 Id = Members.GrabLeaf().AsS32();
	ConstructOrAssign(Dst, Id == INDEX_NONE ? TSharedPtr<FVerseCodeModelValue>() : TSharedPtr<FVerseCodeModelValue>(FValueMembers::Load(Id, Members)), Method);
}

void FConstValueRefBinding::Save(
	Ness::FMemberBuilder& Dst,
	const TSharedRef<const FVerseCodeModelValue>& Src,
	const TSharedRef<const FVerseCodeModelValue>* Default,
	const Ness::FSaveContext& Ctx) const
{
	Dst.Add(MemberIds[0], FAccess::AddConstValue(Src));
}

void FConstValueRefBinding::Load(TSharedRef<const FVerseCodeModelValue>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	Ness::FMemberLoader Members(Src);
	ConstructOrAssign(Dst, FAccess::FindConstValue(Members.GrabLeaf().AsS32()), Method);
}

void FConstValuePtrBinding::Save(
	Ness::FMemberBuilder& Dst,
	const TSharedPtr<const FVerseCodeModelValue>& Src,
	const TSharedPtr<const FVerseCodeModelValue>* Default,
	const Ness::FSaveContext& Ctx) const
{
	Dst.Add(MemberIds[0], Src.IsValid() ? FAccess::AddConstValue(Src.ToSharedRef()) : INDEX_NONE);
}

void FConstValuePtrBinding::Load(TSharedPtr<const FVerseCodeModelValue>& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	Ness::FMemberLoader Members(Src);
	const int32 Id = Members.GrabLeaf().AsS32();
	ConstructOrAssign(Dst, Id == INDEX_NONE ? TSharedPtr<const FVerseCodeModelValue>() : TSharedPtr<const FVerseCodeModelValue>(FAccess::FindConstValue(Id)), Method);
}

void FArchetypeValueChildBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelArchetypeValue::FChild& Src,
	const FVerseCodeModelArchetypeValue::FChild* Default,
	const Ness::FSaveContext& Ctx) const
{
	Dst.AddStruct(MemberIds[0], NameId.BindId, Ness::SaveStruct(&Src.Name, NameId.BindId, Ctx));
	Dst.AddStruct(MemberIds[1], NameId.BindId, Ness::SaveStruct(&Src.SourceName, NameId.BindId, Ctx));
	Dst.AddStruct(MemberIds[2], ValueRefId.BindId, Ness::SaveStruct(&Src.Value, ValueRefId.BindId, Ctx));
	Dst.Add(MemberIds[3], static_cast<int32>(Src.bRequired));
	Dst.Add(MemberIds[4], static_cast<int32>(Src.bInSource));
	Dst.Add(MemberIds[5], static_cast<int32>(Src.bLeftOut));
	Dst.AddStruct(MemberIds[6], ConstValuePtrId.BindId, Ness::SaveStruct(&Src.Omitted, ConstValuePtrId.BindId, Ctx));
}

void FArchetypeValueChildBinding::Load(FVerseCodeModelArchetypeValue::FChild& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	Ness::FMemberLoader Members(Src);
	FName Name;
	Ness::LoadStruct(&Name, Members.GrabStruct());
	FName SourceName;
	Ness::LoadStruct(&SourceName, Members.GrabStruct());
	const TSharedRef<FVerseCodeModelValue> Value = FValueRefBinding::LoadValue(Members.GrabStruct());
	const bool bRequired = Members.GrabLeaf().AsS32() != 0;
	const bool bInSource = Members.GrabLeaf().AsS32() != 0;
	const bool bLeftOut = Members.GrabLeaf().AsS32() != 0;
	TSharedPtr<const FVerseCodeModelValue> Omitted;
	Ness::LoadStruct(&Omitted, Members.GrabStruct());
	ConstructOrAssign(Dst, FVerseCodeModelArchetypeValue::FChild{ Name, SourceName, Value, bRequired, bInSource, bLeftOut, MoveTemp(Omitted) }, Method);
}

void FArrayValueElementBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelArrayValue::FElement& Src,
	const FVerseCodeModelArrayValue::FElement* Default,
	const Ness::FSaveContext& Ctx) const
{
	Dst.AddStruct(MemberIds[0], ValueRefId.BindId, Ness::SaveStruct(&Src.Value, ValueRefId.BindId, Ctx));
	Dst.Add(MemberIds[1], Src.SourceIndex);
}

void FArrayValueElementBinding::Load(FVerseCodeModelArrayValue::FElement& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	Ness::FMemberLoader Members(Src);
	const TSharedRef<FVerseCodeModelValue> Value = FValueRefBinding::LoadValue(Members.GrabStruct());
	const int32 SourceIndex = Members.GrabLeaf().AsS32();
	ConstructOrAssign(Dst, FVerseCodeModelArrayValue::FElement{ Value, SourceIndex }, Method);
}

void FMapValueEntryBinding::Save(
	Ness::FMemberBuilder& Dst,
	const FVerseCodeModelMapValue::FEntry& Src,
	const FVerseCodeModelMapValue::FEntry* Default,
	const Ness::FSaveContext& Ctx) const
{
	const TSharedRef<FVerseCodeModelValue> Pair = Src.Pair;
	Dst.AddStruct(MemberIds[0], ValueRefId.BindId, Ness::SaveStruct(&Pair, ValueRefId.BindId, Ctx));
	Dst.Add(MemberIds[1], Src.SourceIndex);
}

void FMapValueEntryBinding::Load(FVerseCodeModelMapValue::FEntry& Dst, Ness::FStructLoadView Src, Ness::ECustomLoadMethod Method) const
{
	Ness::FMemberLoader Members(Src);
	const TSharedRef<FVerseCodeModelValue> Pair = FValueRefBinding::LoadValue(Members.GrabStruct());
	checkf(Pair->IsA<FVerseCodeModelTupleValue>(), TEXT("A map entry loads as a tuple of its key and its value."));
	const int32 SourceIndex = Members.GrabLeaf().AsS32();
	ConstructOrAssign(Dst, FVerseCodeModelMapValue::FEntry{ StaticCastSharedRef<FVerseCodeModelTupleValue>(Pair), SourceIndex }, Method);
}

} // namespace UE::VerseCodeModel::Serialization::Private
