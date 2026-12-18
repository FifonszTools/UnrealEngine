// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Build.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Containers/StringConv.h"
#include "Serialization/MemoryReader.h"
#include "Tests/EntityMetaDataGeneratedTestTypes.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/Rules/EntityMetaDataPayloadMapping.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Record/EntityMetaDataComponentLevelCodec.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Record/EntityMetaDataRecordFormatInternal.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/UnrealType.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VerseVM/VVMNames.h"

/** Helpers shared by the tests of the generated-struct entity metadata values (EntityMetaDataComponentLevel.h). */
namespace UE::EntityMetaData::Tests::GeneratedUtils
{

/** Size of the versions header leading the bytes EncodeStructDelta writes (Record::FStructDeltaHeader); 0 when unreadable. */
inline int32 GetStructDeltaHeaderSize(TConstArrayView<uint8> InBytes)
{
	FMemoryReaderView Reader(MakeMemoryView(InBytes.GetData(), InBytes.Num()), /*bIsPersistent*/ true);
	UE::EntityMetaData::Record::FStructDeltaHeader Header;
	UE::EntityMetaData::Record::SerializeStructDeltaHeader(Reader, Header);
	return !Reader.IsError() && Header.Format != 0 ? int32(Reader.Tell()) : 0;
}

/**
 * The tables of a record a test writes bytes into and reads them back from, held as a record holds them (FEntityMetaDataSavedRecord::NameTable,
 * AssetPathTable): every block of bytes is written and read with its record's tables, in tests as in production: every name and asset path
 * the bytes use goes to them. Not copyable: Tables refers to the struct's own NameTable and AssetPathTable.
 */
struct FTestRecordTables
{
	TArray<FName> NameTable;
	TArray<FSoftObjectPath> AssetPathTable;
	UE::EntityMetaData::Record::FRecordTables Tables = UE::EntityMetaData::Record::FRecordTables::ForWriting(NameTable, AssetPathTable);

	FTestRecordTables() = default;
	FTestRecordTables(const FTestRecordTables&) = delete;
	FTestRecordTables& operator=(const FTestRecordTables&) = delete;
};

/** One level's bytes as a record holds them: the header, the payload, and the record's tables both were written with. */
struct FTestLevelBytes
{
	TArray<uint8> Header;
	TArray<uint8> Payload;
	TArray<FName> NameTable;
	TArray<FSoftObjectPath> AssetPathTable;

	/**
	 * The tables to write the bytes with: every name the bytes refer to is appended to NameTable, every asset path to AssetPathTable.
	 */
	UE::EntityMetaData::Record::FRecordTables WriteTables()
	{
		return UE::EntityMetaData::Record::FRecordTables::ForWriting(NameTable, AssetPathTable);
	}

	/** The tables to read the bytes with. */
	UE::EntityMetaData::Record::FRecordTables ReadTables() const
	{
		return UE::EntityMetaData::Record::FRecordTables(TConstArrayView<FName>(NameTable), TConstArrayView<FSoftObjectPath>(AssetPathTable));
	}
};

/**
 * Record::EncodeComponentLevel for a test that keeps a level's header and payload bytes apart: InOutComponentLevel encoded over InParentComponentLevel, with
 * OutHeader and OutPayload the bytes of the saved level's Header and Payload (FEntityMetaDataSavedComponentLevel). InOutComponentLevel gets the header
 * operations the encode derives, as Record::EncodeComponentLevel says. False when the encode fails.
 */
inline bool EncodeComponentLevelBytes(const UClass& InComponentClass, const UE::EntityMetaData::Record::FComponentLevel& InParentComponentLevel, UE::EntityMetaData::Record::FComponentLevel& InOutComponentLevel, UE::EntityMetaData::Record::FRecordTables& InOutTables, TArray<uint8>& OutHeader, TArray<uint8>& OutPayload)
{
	FEntityMetaDataSavedComponentLevel Saved;
	const bool bEncoded = UE::EntityMetaData::Record::EncodeComponentLevel(InComponentClass, InParentComponentLevel, InOutComponentLevel, InOutTables, Saved);
	OutHeader = MoveTemp(Saved.Header.Bytes);
	OutPayload = MoveTemp(Saved.Payload.Bytes);
	return bEncoded;
}

/** Leaves of InStruct as (Verse path, property, offset): struct members are walked into, except natively serialized structs, which are one leaf. */
inline void CollectLeaves(const UStruct& InStruct, const FString& InPrefix, int32 InBaseOffset, TArray<TTuple<FString, const FProperty*, int32>>& OutLeaves)
{
	for (TFieldIterator<FProperty> It(&InStruct); It; ++It)
	{
		const FString Name = ::Verse::Names::UEPropToVerseFName(It->GetFName()).ToString();
		const FString Path = InPrefix.IsEmpty() ? Name : InPrefix + TEXT(".") + Name;
		const int32 Offset = InBaseOffset + It->GetOffset_ForInternal();
		const FStructProperty* StructProperty = CastField<FStructProperty>(*It);
		if (StructProperty != nullptr && !StructProperty->Struct->UseNativeSerialization())
		{
			CollectLeaves(*StructProperty->Struct, Path, Offset, OutLeaves);
		}
		else
		{
			OutLeaves.Emplace(Path, *It, Offset);
		}
	}
}

/** Paths of the leaves whose values differ between two values; one entry naming both types when the types differ. */
inline TArray<FString> DifferingLeaves(const FInstancedStruct& InLeft, const FInstancedStruct& InRight)
{
	if (InLeft.GetScriptStruct() != InRight.GetScriptStruct() || InLeft.GetScriptStruct() == nullptr)
	{
		return { FString::Printf(TEXT("<types differ: %s vs %s>"), *GetNameSafe(InLeft.GetScriptStruct()), *GetNameSafe(InRight.GetScriptStruct())) };
	}
	TArray<TTuple<FString, const FProperty*, int32>> Leaves;
	CollectLeaves(*InLeft.GetScriptStruct(), FString(), 0, Leaves);
	TArray<FString> Result;
	for (const TTuple<FString, const FProperty*, int32>& Leaf : Leaves)
	{
		if (!Leaf.Get<1>()->Identical(InLeft.GetMemory() + Leaf.Get<2>(), InRight.GetMemory() + Leaf.Get<2>(), PPF_None))
		{
			Result.Add(Leaf.Get<0>());
		}
	}
	return Result;
}

/** Every leaf as "path=value", for logs. */
inline FString Dump(const FInstancedStruct& InValue)
{
	if (!InValue.IsValid())
	{
		return TEXT("<none>");
	}
	TArray<TTuple<FString, const FProperty*, int32>> Leaves;
	CollectLeaves(*InValue.GetScriptStruct(), FString(), 0, Leaves);
	TStringBuilder<2048> Builder;
	for (const TTuple<FString, const FProperty*, int32>& Leaf : Leaves)
	{
		FString Text;
		Leaf.Get<1>()->ExportTextItem_Direct(Text, InValue.GetMemory() + Leaf.Get<2>(), nullptr, nullptr, PPF_None);
		Builder.Appendf(TEXT("%s%s=%s"), Builder.Len() ? TEXT(", ") : TEXT(""), *Leaf.Get<0>(), *Text.Left(80));
	}
	return FString(Builder.ToView());
}

/** The class path InHeader holds for the subobject at InSubObjectPropertyPath; empty when none. */
inline FSoftClassPath GetSubObjectClassPath(const FEntityMetaDataComponentHeader& InHeader, const FEntityMetaDataRecordPath& InSubObjectPropertyPath)
{
	const FSoftClassPath* ClassPath = InHeader.FindSubObjectClassPath(InSubObjectPropertyPath);
	return ClassPath != nullptr ? *ClassPath : FSoftClassPath();
}

/** A level's header as an instanced struct, empty when unset: what the generic helpers DifferingLeaves and Dump take. */
inline FInstancedStruct ToInstancedStruct(const TOptional<FEntityMetaDataComponentHeader>& InHeader)
{
	return InHeader.IsSet() ? FInstancedStruct::Make(InHeader.GetValue()) : FInstancedStruct();
}

/** DifferingLeaves of two levels' headers. */
inline TArray<FString> DifferingLeaves(const TOptional<FEntityMetaDataComponentHeader>& InLeft, const TOptional<FEntityMetaDataComponentHeader>& InRight)
{
	// Two unset headers are the same
	if (!InLeft.IsSet() && !InRight.IsSet())
	{
		return {};
	}
	return DifferingLeaves(ToInstancedStruct(InLeft), ToInstancedStruct(InRight));
}

/** Dump of a level's header. */
inline FString Dump(const TOptional<FEntityMetaDataComponentHeader>& InHeader)
{
	return Dump(ToInstancedStruct(InHeader));
}

/** Order-independent comparison of two node trees. Leaves with no operation count as absent. */
inline bool AreNodesEqual(const FOverriddenPropertyNode& InLeft, const FOverriddenPropertyNode& InRight)
{
	auto IsEmptyLeaf = [](const FOverriddenPropertyNode& Node)
	{
		return Node.GetOperation() == EOverriddenPropertyOperation::None && Node.GetSubPropertyNodes().IsEmpty();
	};
	auto Covers = [&IsEmptyLeaf](const FOverriddenPropertyNode& From, const FOverriddenPropertyNode& To)
	{
		for (const FOverriddenPropertyNode& SubNode : From.GetSubPropertyNodes())
		{
			if (IsEmptyLeaf(SubNode))
			{
				continue;
			}
			const FOverriddenPropertyNode* Other = To.FindNode(SubNode.GetNodeID());
			if (Other == nullptr || !AreNodesEqual(SubNode, *Other))
			{
				return false;
			}
		}
		return true;
	};
	return InLeft.GetOperation() == InRight.GetOperation() && Covers(InLeft, InRight) && Covers(InRight, InLeft);
}

inline bool AreOperationsEqual(const FOverriddenPropertySet& InLeft, const FOverriddenPropertySet& InRight)
{
	return AreNodesEqual(InLeft.GetRootOverriddenPropertyNode(), InRight.GetRootOverriddenPropertyNode());
}

/** The node of a property path (properties found by Verse name from InStruct, through struct properties), or null. */
inline const FOverriddenPropertyNode* FindNodeByVersePath(const FOverriddenPropertySet& InSet, const UStruct* InStruct, std::initializer_list<FName> InPath)
{
	const FOverriddenPropertyNode* Node = &InSet.GetRootOverriddenPropertyNode();
	for (FName Name : InPath)
	{
		const FProperty* Property = nullptr;
		for (TFieldIterator<FProperty> It(InStruct); InStruct != nullptr && It; ++It)
		{
			if (::Verse::Names::UEPropToVerseFName(It->GetFName()) == Name)
			{
				Property = *It;
				break;
			}
		}
		if (Property == nullptr || Node == nullptr)
		{
			return nullptr;
		}
		Node = Node->FindNode(FOverriddenPropertyNodeID(Property));
		const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
		InStruct = StructProperty != nullptr ? StructProperty->Struct.Get() : nullptr;
	}
	return Node;
}

inline EOverriddenPropertyOperation GetOperationByVersePath(const FOverriddenPropertySet& InSet, const UStruct* InStruct, std::initializer_list<FName> InPath)
{
	const FOverriddenPropertyNode* Node = FindNodeByVersePath(InSet, InStruct, InPath);
	return Node != nullptr ? Node->GetOperation() : EOverriddenPropertyOperation::None;
}

/** The value of a field found by Verse path, or null when the path does not exist or the type does not match. */
template <typename T, typename PropertyType>
const T* FindValueByVersePath(const FInstancedStruct& InValue, std::initializer_list<FName> InPath)
{
	const UStruct* Struct = InValue.GetScriptStruct();
	const uint8* Data = InValue.GetMemory();
	const FProperty* Property = nullptr;
	for (FName Name : InPath)
	{
		Property = nullptr;
		for (TFieldIterator<FProperty> It(Struct); Struct != nullptr && It; ++It)
		{
			if (::Verse::Names::UEPropToVerseFName(It->GetFName()) == Name)
			{
				Property = *It;
				break;
			}
		}
		if (Property == nullptr)
		{
			return nullptr;
		}
		Data = Property->ContainerPtrToValuePtr<uint8>(Data);
		const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
		Struct = StructProperty != nullptr ? StructProperty->Struct.Get() : nullptr;
	}
	return CastField<PropertyType>(Property) != nullptr ? reinterpret_cast<const T*>(Data) : nullptr;
}

/** Whether InBytes hold InText as an ANSI string, as a name serialized as a string does. */
inline bool BytesContainAnsi(TConstArrayView<uint8> InBytes, const FString& InText)
{
	const FTCHARToUTF8 Ansi(*InText);
	const int32 Length = Ansi.Length();
	for (int32 Index = 0; Index + Length <= InBytes.Num(); ++Index)
	{
		if (FMemory::Memcmp(InBytes.GetData() + Index, Ansi.Get(), Length) == 0)
		{
			return true;
		}
	}
	return false;
}

/** Nodes of natively serialized structs that have sub nodes, which their whole-value serialization cannot restore: paths, for a test. */
inline void FindNativeStructSubNodes(const FOverriddenPropertyNode& InNode, const UStruct& InStruct, const FString& InPrefix, TArray<FString>& Out)
{
	for (const FOverriddenPropertyNode& SubNode : InNode.GetSubPropertyNodes())
	{
		for (TFieldIterator<FProperty> It(&InStruct); It; ++It)
		{
			if (FOverriddenPropertyNodeID(*It) != SubNode.GetNodeID())
			{
				continue;
			}
			if (const FStructProperty* StructProperty = CastField<FStructProperty>(*It))
			{
				if (StructProperty->Struct->UseNativeSerialization() && !SubNode.GetSubPropertyNodes().IsEmpty())
				{
					Out.Add(InPrefix + It->GetName());
				}
				FindNativeStructSubNodes(SubNode, *StructProperty->Struct, InPrefix + It->GetName() + TEXT("."), Out);
			}
		}
	}
}

/** What SetExtraRecordedPropertyRules applies, and to which class (null: none). */
struct FExtraRecordedPropertyRulesState
{
	TWeakObjectPtr<const UClass> Class;
	UE::EntityMetaData::Rules::FComponentRecordRulesFactory BaseRules;
	FName Property;
	FName LeftOutProperty;
};

inline FExtraRecordedPropertyRulesState& GetExtraRecordedPropertyRulesState()
{
	static FExtraRecordedPropertyRulesState State;
	return State;
}

/**
 * Real record rules registered for InClass while it is set: the rules that applied to InClass before (copied; none for a class without rules)
 * plus the property named InProperty and without the one named InLeftOutProperty (None: none left out), so that a test changes what is
 * recorded through the registry as a component type would. The test
 * rules win over the rules InClass had only when the test rules are nearer (FindComponentRecordRulesClass: the nearest registered ancestor wins,
 * the first one registered on a tie), so InClass must have no rules registered on itself (a subclass of a class with rules, or a class
 * without any). The test rules are registered by the first call with a class and unregistered by a call with a null InClass, which every
 * test makes before it ends: no validation and no later test sees them. Every call tells the metadata that the rules changed
 * (Tests::Hooks::NotifyComponentRecordRulesChanged).
 */
inline void SetExtraRecordedPropertyRules(const UClass* InClass, FName InProperty, FName InLeftOutProperty = NAME_None)
{
	using namespace UE::EntityMetaData;
	// A handle rather than a scope: the test rules are unregistered by the call with a null InClass, never at shutdown
	static Rules::FComponentRecordRulesHandle Registration;
	FExtraRecordedPropertyRulesState& State = GetExtraRecordedPropertyRulesState();
	// The test rules are inactive while the rules that apply to InClass without the test rules are looked up
	State.Class = nullptr;
	State.BaseRules = nullptr;
	State.Property = NAME_None;
	State.LeftOutProperty = NAME_None;
	if (InClass == nullptr)
	{
		Rules::UnregisterComponentRecordRules(Registration);
		Registration = Rules::FComponentRecordRulesHandle();
	}
	else
	{
		if (!Registration.IsValid())
		{
			Registration = Rules::RegisterComponentRecordRules([]() -> const UClass* { return GetExtraRecordedPropertyRulesState().Class.Get(); }, [](const UObject& Component)
			{
				const FExtraRecordedPropertyRulesState& Current = GetExtraRecordedPropertyRulesState();
				Rules::FComponentRecordRules RecordRules = Current.BaseRules ? Current.BaseRules(Component) : Rules::FComponentRecordRules();
				TFunction<bool(const UObject&, const FProperty&)> BaseShouldRecord = MoveTemp(RecordRules.ShouldRecord);
				RecordRules.ShouldRecord = [BaseShouldRecord = MoveTemp(BaseShouldRecord), Extra = Current.Property, LeftOut = Current.LeftOutProperty](const UObject& Object, const FProperty& Recorded)
				{
					if (!LeftOut.IsNone() && Recorded.GetFName() == LeftOut)
					{
						return false;
					}
					return (BaseShouldRecord && BaseShouldRecord(Object, Recorded)) || (!Extra.IsNone() && Recorded.GetFName() == Extra);
				};
				return RecordRules;
			});
		}
		const Rules::FComponentRecordRulesFactory* BaseRules = nullptr;
		if (Rules::FindComponentRecordRulesClass(*InClass, &BaseRules) != nullptr && BaseRules != nullptr)
		{
			State.BaseRules = *BaseRules;
		}
		State.Class = InClass;
		State.Property = InProperty;
		State.LeftOutProperty = InLeftOutProperty;
	}
	UE::EntityMetaData::Tests::Hooks::NotifyComponentRecordRulesChanged();
}

/**
 * An editable bool property of InMeshClass for a test to have unrecorded: one the mesh component's rules do not record, else one they
 * record that the mesh visualization does not read (a collision setting), which the test's rules must then leave out
 * (SetExtraRecordedPropertyRules, InLeftOutProperty); null when there is none.
 */
inline const FBoolProperty* FindBoolToLeaveUnrecorded(const UClass& InMeshClass)
{
	const TArray<const FProperty*> Recorded = UE::EntityMetaData::Generated::GetRecordedProperties(InMeshClass);
	const FBoolProperty* RecordedBool = nullptr;
	for (TFieldIterator<FBoolProperty> It(&InMeshClass); It; ++It)
	{
		if (!It->HasAnyPropertyFlags(CPF_Edit) || It->HasAnyPropertyFlags(CPF_Transient | CPF_SkipSerialization | CPF_Deprecated))
		{
			continue;
		}
		if (!Recorded.Contains(*It))
		{
			return *It;
		}
		if (RecordedBool == nullptr && !UE::EntityMetaData::Read::IsMeshVisualizationField(It->GetFName()))
		{
			RecordedBool = *It;
		}
	}
	return RecordedBool;
}

/** The source class the switchable test mapping reads from now (null: UEntityMetaDataTestMappingSource, which fits it). */
inline TWeakObjectPtr<const UClass>& GetSwitchableSource()
{
	static TWeakObjectPtr<const UClass> Source;
	return Source;
}

inline const TCHAR* const SwitchableMappingName = TEXT("PayloadMappingTest.Switchable");

/**
 * Registers, once per session, a mapping from the test source class onto FEntityMetaDataTestMappingDestination, copying Amount. The
 * mapping fits whenever no test switched the mapping's source class (GetSwitchableSource), so the RecordValidations test finds no error
 * in the mapping; with the source switched to UEntityMetaDataTestMappingSourceWithoutField, the mapping no longer fits, as after a
 * rebuild that replaced the source class with one that lost the field.
 */
inline void RegisterSwitchableMapping()
{
	static const bool bRegistered = []()
	{
		UE::EntityMetaData::Rules::FPayloadMapping Mapping;
		Mapping.Name = SwitchableMappingName;
		Mapping.GetSourceClass = []() -> const UClass* { return GetSwitchableSource().IsValid() ? GetSwitchableSource().Get() : UEntityMetaDataTestMappingSource::StaticClass(); };
		Mapping.GetDestinationStruct = []() -> const UScriptStruct* { return FEntityMetaDataTestMappingDestination::StaticStruct(); };
		UE::EntityMetaData::Rules::RegisterPayloadMapping(MoveTemp(Mapping));
		return true;
	}();
}

} // namespace UE::EntityMetaData::Tests::GeneratedUtils

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
