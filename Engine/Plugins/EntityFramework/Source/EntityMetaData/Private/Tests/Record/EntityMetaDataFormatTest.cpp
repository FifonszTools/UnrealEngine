// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "Component.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "EntityMetaDataPackageScan.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "EntityMetaDataStore.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "LevelEntity.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/Compose/EntityMetaDataComposeEntityRecordLevel.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MetaData/Record/EntityMetaDataAssetPaths.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Record/EntityMetaDataComponentLevelCodec.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Record/EntityMetaDataRecordFormatInternal.h"
#include "MetaData/Tests/EntityMetaDataSimulatedSave.h"
#include "MetaData/Write/EntityMetaDataBuildRecord.h"
#include "MeshEntityComponent.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "SceneGraphUtil.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/PackageStructuredMetadata.h"
#include "UObject/PackageStructuredMetadataFormat.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/TextProperty.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "MetaData/Record/EntityMetaDataRecordPath.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "MetaData/Write/EntityMetaDataCaptureComponentLevel.h"
#include "Misc/StringBuilder.h"
#include "UObject/OverridableManager.h"

/*
 * The record's encoding: what the record's bytes refer to stays in the package's own tables. Names and asset paths go through the
 * record's tables (FEntityMetaDataSavedRecord::NameTable, AssetPathTable); classes are never in the bytes and come from the package's export table
 * (FEntityMetaDataRecordDecoded::ExportClasses); a record of another format version is ignored.
 */
namespace UE::EntityMetaData::Tests::Format
{

using namespace UE::EntityMetaData::Generated;
using UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables;
using UE::EntityMetaData::Tests::Utils::FindMeshComponent;

/**
 * The root entity (the default object of the prefab's generated class) of a truck prefab made for the test in InFolder
 * (UE::EntityMetaData::Tests::Content::MakeTruckPrefab: a root with a transform, a rotate_self component and a truck mesh, and child
 * entities); null, with errors added to InTest, when the prefab cannot be made.
 */
static verse::entity* MakeTruckPrefabRoot(FAutomationTestBase& InTest, const FString& InFolder)
{
	const UEntityPrefab* Prefab = UE::EntityMetaData::Tests::Content::MakeTruckPrefab(InTest, InFolder);
	return Prefab != nullptr ? Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

/** An override set saying the whole value is this level's. */
static FOverriddenPropertySet MakeWholeOverrides()
{
	FOverriddenPropertySet Overrides;
	Overrides.GetRootOverriddenPropertyNode().SetOperation(EOverriddenPropertyOperation::Replace);
	return Overrides;
}

/** Records InOperation on the key InKey of the map property InMap in InOutOverrides (the map's and the root's nodes Modified). */
template<typename KeyType>
static void SetMapKeyOperation(const FMapProperty& InMap, const KeyType& InKey, EOverriddenPropertyOperation InOperation, FOverriddenPropertySet& InOutOverrides)
{
	FOverriddenPropertyNode& Root = InOutOverrides.GetRootOverriddenPropertyNode();
	if (Root.GetOperation() == EOverriddenPropertyOperation::None)
	{
		Root.SetOperation(EOverriddenPropertyOperation::Modified);
	}
	FOverriddenPropertyNode* MapNode = Root.FindNode(FOverriddenPropertyNodeID(&InMap));
	if (MapNode == nullptr)
	{
		MapNode = InOutOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, Root, FOverriddenPropertyNodeID(&InMap));
	}
	InOutOverrides.RestoreSubPropertyOperation(InOperation, *MapNode, FOverriddenPropertyNodeID::FromMapKey(InMap.KeyProp, &InKey));
}

/** The operation InOverrides holds on the key InKey of the map property InMap; None when InOverrides holds no operation on that key. */
template<typename KeyType>
static EOverriddenPropertyOperation GetMapKeyOperation(const FOverriddenPropertySet& InOverrides, const FMapProperty& InMap, const KeyType& InKey)
{
	const FOverriddenPropertyNode* MapNode = InOverrides.GetRootOverriddenPropertyNode().FindNode(FOverriddenPropertyNodeID(&InMap));
	const FOverriddenPropertyNode* KeyNode = MapNode != nullptr ? MapNode->FindNode(FOverriddenPropertyNodeID::FromMapKey(InMap.KeyProp, &InKey)) : nullptr;
	return KeyNode != nullptr ? KeyNode->GetOperation() : EOverriddenPropertyOperation::None;
}

static const FMapProperty& GetSubObjectsProperty()
{
	return *CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentHeader, SubObjects)));
}

static const FMapProperty& GetComponentsProperty()
{
	return *CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentLevelMap::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentLevelMap, Components)));
}

/** Whether InBytes hold InText's UTF-8 bytes anywhere (an ASCII string serialized as an FString holds them). */
static bool HoldsString(TConstArrayView<uint8> InBytes, const FString& InText)
{
	const FTCHARToUTF8 Utf8(*InText);
	const int32 Length = Utf8.Length();
	for (int32 Index = 0; Index + Length <= InBytes.Num(); ++Index)
	{
		if (FMemory::Memcmp(InBytes.GetData() + Index, Utf8.Get(), Length) == 0)
		{
			return true;
		}
	}
	return false;
}

/** The record the hooks of InEntity add to InBuilder, decoded; false when none. */
static bool FindContributedRecord(UE::PackageStructuredMetadata::FBuilder& InBuilder, const UObject& InEntity, FEntityMetaDataSavedRecord& OutRecord)
{
	for (UE::PackageStructuredMetadata::FBuilder::FPending& Pending : InBuilder.GetPending())
	{
		if (Pending.Object == &InEntity && Pending.Value.GetScriptStruct() == FEntityMetaDataSavedRecord::StaticStruct())
		{
			OutRecord = Pending.Value.Get<FEntityMetaDataSavedRecord>();
			return true;
		}
	}
	return false;
}

} // namespace UE::EntityMetaData::Tests::Format

/**
 * The record's tables (FRecordTables), which every block of bytes is written and read with: every name and every soft object path are
 * indices into the tables; read back with the tables, the values are the same; with another record's tables, bytes referring to the tables
 * fail to read. A name the bytes hold as a string (the index -1, then the string) is unreadable: -1 is an index the record's names do not
 * hold. Writing into the tables of a record being read, and an object reference, are refused.
 *
 * Example: a struct with a list of names FormatTestHeldName, FormatTestOtherName, FormatTestHeldName: the record's names hold each of the
 * two names once, and the bytes hold neither as a string; name list bytes written by hand with FormatTestOtherName as a string are
 * unreadable and read as no names.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatTablesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Format.Tables", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataFormatTablesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::Format;

	static const FName ListField(TEXT("FormatTestList"));
	static const FName AssetField(TEXT("FormatTestAsset"));
	static const FName HeldName(TEXT("FormatTestHeldName"));
	static const FName OtherName(TEXT("FormatTestOtherName"));
	static const FString AssetPath(TEXT("/Game/FormatTest/Asset.Asset"));
	const UScriptStruct* Type = MakeGeneratedStruct(TEXT("EntityMetaDataFormatTest_Tables"), [](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		FArrayProperty* List = new FArrayProperty(&InOwner, ListField);
		List->AddCppProperty(new FNameProperty(List, ListField));
		OutFields.Add(List);
		FSoftObjectProperty* Asset = new FSoftObjectProperty(&InOwner, AssetField);
		Asset->PropertyClass = UObject::StaticClass();
		OutFields.Add(Asset);
	});
	UTEST_NOT_NULL("The test type", Type);

	FInstancedStruct Value(Type);
	TArray<FName>& List = *CastFieldChecked<FArrayProperty>(Type->FindPropertyByName(ListField))->ContainerPtrToValuePtr<TArray<FName>>(Value.GetMutableMemory());
	List = { HeldName, OtherName, HeldName };
	CastFieldChecked<FSoftObjectProperty>(Type->FindPropertyByName(AssetField))->SetPropertyValue_InContainer(Value.GetMutableMemory(), FSoftObjectPtr(FSoftObjectPath(AssetPath)));
	const FInstancedStruct Defaults(Type);

	// With tables: every name and the path by index
	TArray<FName> Names;
	TArray<FSoftObjectPath> AssetPaths;
	UE::EntityMetaData::Record::FRecordTables WriteTables = UE::EntityMetaData::Record::FRecordTables::ForWriting(Names, AssetPaths);
	FOverriddenPropertySet Overrides = MakeWholeOverrides();
	TArray<uint8> Bytes;
	UTEST_TRUE("Written with tables", UE::EntityMetaData::Record::EncodeStructDelta(*Type, Value.GetMutableMemory(), Defaults.GetMemory(), Overrides, WriteTables, Bytes));
	TestTrue(TEXT("The held name is in the names"), Names.Contains(HeldName));
	TestTrue(TEXT("The other name is in the names"), Names.Contains(OtherName));
	TestEqual(TEXT("The held name is in the names once"), Names.FilterByPredicate([](FName Name) { return Name == HeldName; }).Num(), 1);
	TestEqual(TEXT("The asset path is in the asset paths"), AssetPaths.Num() == 1 ? AssetPaths[0].ToString() : FString(), AssetPath);
	TestFalse(TEXT("The bytes do not hold the asset path"), HoldsString(Bytes, AssetPath));
	TestFalse(TEXT("The bytes do not hold the held name"), HoldsString(Bytes, HeldName.ToString()));
	TestFalse(TEXT("The bytes do not hold the other name"), HoldsString(Bytes, OtherName.ToString()));

	FInstancedStruct Read(Type);
	FOverriddenPropertySet ReadOverrides;
	const UE::EntityMetaData::Record::FRecordTables ReadTables(Names, AssetPaths);
	UTEST_TRUE("Read with the tables", UE::EntityMetaData::Record::DecodeStructDelta(*Type, Defaults.GetMemory(), Bytes, ReadTables, Read.GetMutableMemory(), ReadOverrides));
	TestTrue(TEXT("Read with the tables: the same values"), Type->CompareScriptStruct(Read.GetMemory(), Value.GetMemory(), PPF_None));
	FInstancedStruct ReadOther(Type);
	FOverriddenPropertySet ReadOtherOverrides;
	const UE::EntityMetaData::Record::FRecordTables OtherTables{ TConstArrayView<FName>(), TConstArrayView<FSoftObjectPath>() };
	// The format functions log nothing: the reason of a failure comes back to the caller, which logs it. The engine's reader of the overrides
	// logs where the read stopped (FOverridableManager::SerializeStruct)
	AddExpectedMessagePlain(TEXT("read 5 bytes of the overrides"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	FString OtherTablesError;
	TestFalse(TEXT("Read with another record's tables: unreadable"), UE::EntityMetaData::Record::DecodeStructDelta(*Type, Defaults.GetMemory(), Bytes, OtherTables, ReadOther.GetMutableMemory(), ReadOtherOverrides, &OtherTablesError));
	TestTrue(*FString::Printf(TEXT("Read with another record's tables: the reason names the missing name ('%s')"), *OtherTablesError), OtherTablesError.Contains(TEXT("which the record's names do not hold")));

	// A name held as a string is unreadable: name list bytes written by hand in their format, the format byte, the removed entities (one
	// name, as a string), the replacing components (none), the whole flag
	TArray<uint8> StringNameBytes;
	{
		FMemoryWriter Writer(StringNameBytes);
		uint8 ListFormat = 1;
		int32 NumRemoved = 1;
		int32 AsString = -1;
		FString String = OtherName.ToString();
		int32 NumReplacing = 0;
		bool bWhole = false;
		Writer << ListFormat << NumRemoved << AsString << String << NumReplacing << bWhole;
	}
	TArray<FName> StringRemoved;
	TArray<FName> StringReplacing;
	FString StringNameError;
	TestFalse(TEXT("A name held as a string: unreadable"), UE::EntityMetaData::Record::DecodeRecordNameLists(StringNameBytes, OtherTables, StringRemoved, StringReplacing, nullptr, &StringNameError));
	TestTrue(*FString::Printf(TEXT("A name held as a string: the reason says the lists are unreadable ('%s')"), *StringNameError), StringNameError.Contains(TEXT("record name lists are unreadable")));
	TestTrue(TEXT("A name held as a string: no names read"), StringRemoved.IsEmpty() && StringReplacing.IsEmpty());

	// Writing into the tables of a record being read is refused: the tables of a record being read take no name and no path
	UE::EntityMetaData::Record::FRecordTables Reading{ TConstArrayView<FName>(Names), TConstArrayView<FSoftObjectPath>(AssetPaths) };
	FOverriddenPropertySet ReadingOverrides = MakeWholeOverrides();
	TArray<uint8> ReadingBytes;
	FString ReadingError;
	TestFalse(TEXT("Written into a read record's tables: refused"), UE::EntityMetaData::Record::EncodeStructDelta(*Type, Value.GetMutableMemory(), Defaults.GetMemory(), ReadingOverrides, Reading, ReadingBytes, &ReadingError));
	TestTrue(*FString::Printf(TEXT("Written into a read record's tables: the reason says so ('%s')"), *ReadingError), ReadingError.Contains(TEXT("bytes written into the tables of a record being read")));

	// Refused for names alone too
	static const FName NameField(TEXT("FormatTestName"));
	const UScriptStruct* NameType = MakeGeneratedStruct(TEXT("EntityMetaDataFormatTest_NameOnly"), [](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		OutFields.Add(new FNameProperty(&InOwner, NameField));
	});
	UTEST_NOT_NULL("The name-only test type", NameType);
	FInstancedStruct NameValue(NameType);
	CastFieldChecked<FNameProperty>(NameType->FindPropertyByName(NameField))->SetPropertyValue_InContainer(NameValue.GetMutableMemory(), OtherName);
	const FInstancedStruct NameDefaults(NameType);
	FOverriddenPropertySet NameOverrides = MakeWholeOverrides();
	TArray<uint8> NameBytes;
	TestFalse(TEXT("Names only, written into a read record's tables: refused"), UE::EntityMetaData::Record::EncodeStructDelta(*NameType, NameValue.GetMutableMemory(), NameDefaults.GetMemory(), NameOverrides, Reading, NameBytes));

	// An object reference is refused
	const UScriptStruct* ObjectType = MakeGeneratedStruct(TEXT("EntityMetaDataFormatTest_Object"), [](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		FObjectProperty* Object = new FObjectProperty(&InOwner, TEXT("FormatTestObject"));
		Object->PropertyClass = UObject::StaticClass();
		OutFields.Add(Object);
	});
	FInstancedStruct ObjectValue(ObjectType);
	FOverriddenPropertySet ObjectOverrides = MakeWholeOverrides();
	TArray<uint8> ObjectBytes;
	FString ObjectError;
	TestFalse(TEXT("An object reference is refused"), UE::EntityMetaData::Record::EncodeStructDelta(*ObjectType, ObjectValue.GetMutableMemory(), nullptr, ObjectOverrides, WriteTables, ObjectBytes, &ObjectError));
	TestTrue(*FString::Printf(TEXT("An object reference is refused: the reason says so ('%s')"), *ObjectError), ObjectError.Contains(TEXT("a record's bytes cannot hold an object reference")));
	return true;
}

/**
 * A text (FText) is refused by the record's bytes, as an object reference is: written through the record's archive, the encode fails
 * cleanly. A text read back without the package it was saved in would not be the one loading gives (localization namespace, string tables).
 *
 * Example: a struct with one text field FormatTestText holding "FormatTestTextValue", written whole over defaults holding an empty text:
 * EncodeStructDelta returns false.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatTextRefusedTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Format.TextRefused", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataFormatTextRefusedTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::Format;

	static const FName TextField(TEXT("FormatTestText"));
	const UScriptStruct* TextType = MakeGeneratedStruct(TEXT("EntityMetaDataFormatTest_Text"), [](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		OutFields.Add(new FTextProperty(&InOwner, TextField));
	});
	UTEST_NOT_NULL("The text test type", TextType);
	const FTextProperty* TextProperty = CastFieldChecked<FTextProperty>(TextType->FindPropertyByName(TextField));
	const FInstancedStruct Defaults(TextType);

	TArray<FName> Names;
	TArray<FSoftObjectPath> AssetPaths;
	UE::EntityMetaData::Record::FRecordTables WriteTables = UE::EntityMetaData::Record::FRecordTables::ForWriting(Names, AssetPaths);
	FInstancedStruct Value(TextType);
	TextProperty->SetPropertyValue_InContainer(Value.GetMutableMemory(), FText::FromString(TEXT("FormatTestTextValue")));
	FOverriddenPropertySet Overrides = MakeWholeOverrides();
	TArray<uint8> Bytes;
	FString TextError;
	TestFalse(TEXT("A text written: refused"), UE::EntityMetaData::Record::EncodeStructDelta(*TextType, Value.GetMutableMemory(), Defaults.GetMemory(), Overrides, WriteTables, Bytes, &TextError));
	TestTrue(*FString::Printf(TEXT("A text written: the reason says so ('%s')"), *TextError), TextError.Contains(TEXT("a record's bytes cannot hold a text")));
	return true;
}

/**
 * FRecordTables::Truncate drops what a block of bytes added since a mark (FRecordTables::GetMark), names and asset paths: the entries from before
 * the mark keep their index, and a dropped entry added again gets the next index, not the one it had. No effect on the tables of a record
 * being read.
 *
 * Example: the names hold FormatTestKept; after the mark, FormatTestKept again and 256 new names are added; truncated, the names hold
 * FormatTestKept only, and FormatTestDropped1 added again gets index 1.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatTablesTruncateTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Format.TablesTruncate", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataFormatTablesTruncateTest::RunTest(const FString& Parameters)
{
	using UE::EntityMetaData::Record::FRecordTables;
	static const FName KeptName(TEXT("FormatTestKept"));
	const FSoftObjectPath KeptPath(TEXT("/Game/FormatTest/Kept.Kept"));
	constexpr int32 NumDropped = 256;

	TArray<FName> Names;
	TArray<FSoftObjectPath> AssetPaths;
	FRecordTables Tables = FRecordTables::ForWriting(Names, AssetPaths);
	UTEST_EQUAL("The kept name's index", Tables.AddName(KeptName), 0);
	UTEST_EQUAL("The kept path's index", Tables.AddAssetPath(KeptPath), 0);

	const FRecordTables::FTablesMark Mark = Tables.GetMark();
	TestEqual(TEXT("The mark: the names"), Mark.NumNames, 1);
	TestEqual(TEXT("The mark: the asset paths"), Mark.NumAssetPaths, 1);

	// After the mark: an entry from before the mark again, then new entries
	TestEqual(TEXT("The kept name again: its index"), Tables.AddName(KeptName), 0);
	TestEqual(TEXT("The kept path again: its index"), Tables.AddAssetPath(KeptPath), 0);
	for (int32 Index = 0; Index < NumDropped; ++Index)
	{
		Tables.AddName(FName(*FString::Printf(TEXT("FormatTestDropped%d"), Index)));
		Tables.AddAssetPath(FSoftObjectPath(FString::Printf(TEXT("/Game/FormatTest/Dropped%d.Dropped%d"), Index, Index)));
	}
	TestEqual(TEXT("Before the truncation: the names"), Names.Num(), 1 + NumDropped);
	TestEqual(TEXT("Before the truncation: the asset paths"), AssetPaths.Num(), 1 + NumDropped);

	Tables.Truncate(Mark);
	TestEqual(TEXT("Truncated: the names"), Names.Num(), 1);
	TestEqual(TEXT("Truncated: the asset paths"), AssetPaths.Num(), 1);
	TestEqual(TEXT("Truncated: the kept name"), Names.Num() == 1 ? Names[0] : NAME_None, KeptName);
	TestEqual(TEXT("Truncated: the kept name keeps its index"), Tables.AddName(KeptName), 0);
	TestEqual(TEXT("Truncated: the kept path keeps its index"), Tables.AddAssetPath(KeptPath), 0);

	// A dropped entry added again is appended, at the next index: its old index would point past the end of the tables
	TestEqual(TEXT("A dropped name added again: the next index"), Tables.AddName(FName(TEXT("FormatTestDropped1"))), 1);
	TestEqual(TEXT("A dropped path added again: the next index"), Tables.AddAssetPath(FSoftObjectPath(TEXT("/Game/FormatTest/Dropped1.Dropped1"))), 1);
	TestEqual(TEXT("A dropped name added again: appended"), Names.Num(), 2);
	TestEqual(TEXT("A dropped path added again: appended"), AssetPaths.Num(), 2);
	TestEqual(TEXT("Another dropped name: the index after"), Tables.AddName(FName(TEXT("FormatTestDropped0"))), 2);

	// The tables of a record being read: no mark, and no effect
	FRecordTables Reading{ TConstArrayView<FName>(Names), TConstArrayView<FSoftObjectPath>(AssetPaths) };
	const FRecordTables::FTablesMark ReadingMark = Reading.GetMark();
	TestEqual(TEXT("Reading: the mark is zero"), ReadingMark.NumNames + ReadingMark.NumAssetPaths, 0);
	Reading.Truncate(ReadingMark);
	TestEqual(TEXT("Reading: the names are kept"), Names.Num(), 3);
	return true;
}

/**
 * The map delta writes the keys of Add and Modified entries whatever their values, even values equal to the defaults: a header entry or a
 * component entry whose saved fields are all default is still listed, with its operation (FMapProperty::SerializeItem, a pair's value written
 * whole), so a component listed without values and an entry whose class is not in the bytes need no marker field.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatDefaultValuedKeysTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Format.DefaultValuedKeysWritten", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataFormatDefaultValuedKeysTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::Format;

	// Header entries are keyed by record paths (here of one segment each); the component map below by a component name
	const FEntityMetaDataRecordPath InheritedAdd(FName(TEXT("FormatTestInheritedAdd")));
	const FEntityMetaDataRecordPath InheritedModified(FName(TEXT("FormatTestInheritedModified")));
	const FEntityMetaDataRecordPath New(FName(TEXT("FormatTestNew")));
	const FEntityMetaDataRecordPath Untouched(FName(TEXT("FormatTestUntouched")));
	const FName NewComponent(TEXT("FormatTestNew"));
	FEntityMetaDataSavedComponentHeader Parent;
	for (const FEntityMetaDataRecordPath& Key : { InheritedAdd, InheritedModified, Untouched })
	{
		FEntityMetaDataSavedComponentSubObjectEntry& Entry = Parent.SubObjects.Add(Key);
		Entry.SubObjectNameChain = { FName(TEXT("FormatTestParentObject")) };
		Entry.bValuesOnly = true;
	}
	FEntityMetaDataSavedComponentHeader Level = Parent;
	Level.SubObjects[InheritedAdd] = FEntityMetaDataSavedComponentSubObjectEntry();
	Level.SubObjects[InheritedModified] = FEntityMetaDataSavedComponentSubObjectEntry();
	Level.SubObjects.Add(New);
	FOverriddenPropertySet Overrides;
	SetMapKeyOperation(GetSubObjectsProperty(), InheritedAdd, EOverriddenPropertyOperation::Add, Overrides);
	SetMapKeyOperation(GetSubObjectsProperty(), InheritedModified, EOverriddenPropertyOperation::Modified, Overrides);
	SetMapKeyOperation(GetSubObjectsProperty(), New, EOverriddenPropertyOperation::Add, Overrides);
	TArray<uint8> Bytes;
	FTestRecordTables RecordTables;
	UTEST_TRUE("Header written", EncodeStructDelta(*FEntityMetaDataSavedComponentHeader::StaticStruct(), &Level, &Parent, Overrides, RecordTables.Tables, Bytes));
	FEntityMetaDataSavedComponentHeader Read;
	FOverriddenPropertySet ReadOverrides;
	UTEST_TRUE("Header read", DecodeStructDelta(*FEntityMetaDataSavedComponentHeader::StaticStruct(), &Parent, Bytes, RecordTables.Tables, &Read, ReadOverrides));
	for (const FEntityMetaDataRecordPath& Key : { InheritedAdd, InheritedModified, New })
	{
		const FEntityMetaDataSavedComponentSubObjectEntry* Entry = Read.SubObjects.Find(Key);
		TestNotNull(*FString::Printf(TEXT("%s: listed"), *Key.ToString()), Entry);
		TestTrue(*FString::Printf(TEXT("%s: its default values are read over the inherited ones"), *Key.ToString()), Entry != nullptr && Entry->SubObjectNameChain.IsEmpty() && !Entry->bValuesOnly);
	}
	TestEqual(TEXT("Inherited Add: Add"), GetMapKeyOperation(ReadOverrides, GetSubObjectsProperty(), InheritedAdd), EOverriddenPropertyOperation::Add);
	TestEqual(TEXT("Inherited Modified: Modified"), GetMapKeyOperation(ReadOverrides, GetSubObjectsProperty(), InheritedModified), EOverriddenPropertyOperation::Modified);
	TestEqual(TEXT("New: Add"), GetMapKeyOperation(ReadOverrides, GetSubObjectsProperty(), New), EOverriddenPropertyOperation::Add);
	TestEqual(TEXT("Untouched: no operation"), GetMapKeyOperation(ReadOverrides, GetSubObjectsProperty(), Untouched), EOverriddenPropertyOperation::None);
	TestTrue(TEXT("Untouched: the inherited entry"), Read.SubObjects.Contains(Untouched) && Read.SubObjects[Untouched].bValuesOnly);

	// A component listed without values: an Add entry with empty header and payload
	FEntityMetaDataSavedComponentLevelMap InheritedMap;
	FEntityMetaDataSavedComponentLevelMap Map;
	Map.Components.Add(NewComponent);
	FOverriddenPropertySet MapOverrides;
	SetMapKeyOperation(GetComponentsProperty(), NewComponent, EOverriddenPropertyOperation::Add, MapOverrides);
	TArray<uint8> MapBytes;
	UTEST_TRUE("Component map written", EncodeStructDelta(*FEntityMetaDataSavedComponentLevelMap::StaticStruct(), &Map, &InheritedMap, MapOverrides, RecordTables.Tables, MapBytes));
	FEntityMetaDataSavedComponentLevelMap ReadMap;
	FOverriddenPropertySet ReadMapOverrides;
	UTEST_TRUE("Component map read", DecodeStructDelta(*FEntityMetaDataSavedComponentLevelMap::StaticStruct(), &InheritedMap, MapBytes, RecordTables.Tables, &ReadMap, ReadMapOverrides));
	TestTrue(TEXT("A component listed without values is read back"), ReadMap.Components.Contains(NewComponent));
	TestEqual(TEXT("A component listed without values: Add"), GetMapKeyOperation(ReadMapOverrides, GetComponentsProperty(), NewComponent), EOverriddenPropertyOperation::Add);
	return true;
}

/**
 * A record whose classes were not filled from the record's package (FEntityMetaDataRecordDecoded::ExportClasses unset: read from the
 * record's bytes alone) is refused by compose (ComposeEntityRecordLevel): every component the record lists is unknown, and the record is unresolved
 * as a whole.
 * Shown with the record of the truck prefab's root (MakeTruckPrefabRoot), built from the live entity with the classes a scan would give it
 * (filled, Tests::Hooks::BuildEntityRecordWithClasses) and then emptied of the record's classes. Read anyway, the record's components would have no class.
 *
 * Set and empty is another case: the classes were filled and the package saves no object of the entity. Each listed component then has no
 * export and is left out by name, and a record listing no component resolves either way.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatUnfilledRecordTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Format.UnfilledRecordRefused", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataFormatUnfilledRecordTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::Format;

	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("FormatUnfilledRecord"));
	const verse::entity* Root = MakeTruckPrefabRoot(*this, TestContent.GetPackagePath());
	UTEST_NOT_NULL("The truck prefab", Root);
	FEntityMetaDataSavedRecord Record;
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save(Root);
	UE::EntityMetaData::Write::BuildEntityRecord(Save.GetContext(), *Root, Record);
	TestFalse(TEXT("BuildEntityRecord leaves the classes unset: the save writes none"), Record.Decoded.ExportClasses.IsSet());
	UE::EntityMetaData::Tests::Hooks::BuildEntityRecordWithClasses(Save.GetContext(), *Root, Record);
	UTEST_TRUE("The record lists components", !Record.ComponentsDelta.IsEmpty());
	TestTrue(TEXT("BuildEntityRecordWithClasses fills the classes"), Record.Decoded.ExportClasses.IsSet() && !Record.Decoded.ExportClasses->ClassesByExportKey.IsEmpty());
	FEntityMetaDataComposedRecord Composed;
	TestTrue(TEXT("Filled: the record resolves"), UE::EntityMetaData::Compose::ComposeEntityRecordLevel(nullptr, Record, Composed, /*bPrefabLevel*/ true));
	TestTrue(TEXT("Filled: nothing unresolved"), Composed.UncomposedComponents.IsEmpty() && !Composed.bComponentListUnknown);

	FEntityMetaDataSavedRecord Unfilled = Record;
	Unfilled.Decoded.ExportClasses.Reset();
	FEntityMetaDataComposedRecord UnfilledComposed;
	AddExpectedMessagePlain(TEXT("was not read with its package's classes"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
	AddExpectedMessagePlain(TEXT("is not among its package's objects"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	TestFalse(TEXT("Unfilled: refused"), UE::EntityMetaData::Compose::ComposeEntityRecordLevel(nullptr, Unfilled, UnfilledComposed, /*bPrefabLevel*/ true));
	TestTrue(TEXT("Unfilled: the record is unresolved as a whole, not component by component"), UnfilledComposed.bComponentListUnknown && UnfilledComposed.UncomposedComponents.IsEmpty());
	TestTrue(TEXT("Unfilled: no component resolves"), UnfilledComposed.Components.IsEmpty());

	// Set and empty: the classes were filled, and the package saves no object of the entity, so each component the record lists has no
	// export, and is left out on its own (the record is not refused as a whole)
	FEntityMetaDataSavedRecord FilledEmpty = Record;
	FilledEmpty.Decoded.ExportClasses.Emplace();
	FEntityMetaDataComposedRecord FilledEmptyComposed;
	TestFalse(TEXT("Filled and empty: components without an export are not resolved"), UE::EntityMetaData::Compose::ComposeEntityRecordLevel(nullptr, FilledEmpty, FilledEmptyComposed, /*bPrefabLevel*/ true));
	TestFalse(TEXT("Filled and empty: not unresolved as a whole"), FilledEmptyComposed.bComponentListUnknown);
	TestFalse(TEXT("Filled and empty: each listed component is unresolved by name"), FilledEmptyComposed.UncomposedComponents.IsEmpty());

	// A record listing no component reads the same unset or set: nothing to give a class to
	FEntityMetaDataSavedRecord NoComponents;
	FEntityMetaDataComposedRecord NoComponentsComposed;
	TestTrue(TEXT("No component, unset classes: resolves"), UE::EntityMetaData::Compose::ComposeEntityRecordLevel(nullptr, NoComponents, NoComponentsComposed, /*bPrefabLevel*/ true));
	return true;
}

/**
 * The classes of a level's own header entries: never in the level's bytes. An entry takes the class of the export of the entry's object
 * (FEntityMetaDataExportClasses::FindSubObjectExportClass, at FEntityMetaDataSavedComponentSubObjectEntry::SubObjectNameChain), and a level holding
 * an entry whose object has no export fails to read.
 *
 * Shown with the truck mesh component class of the truck prefab's root (MakeTruckPrefabRoot) and the first top-level subobject entry of
 * the class's defaults level, saved as an Add entry of a level over those defaults:
 * - without an export: fails to read (the package would save the object, so the object needs an export);
 * - with an export: resolves to the export's class and the object's name.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatOwnEntryClassesTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Format.OwnEntryClasses", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataFormatOwnEntryClassesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::Format;

	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("FormatOwnEntryClasses"));
	const verse::entity* Root = MakeTruckPrefabRoot(*this, TestContent.GetPackagePath());
	const verse::mesh_component* Mesh = Root != nullptr ? FindMeshComponent(*Root) : nullptr;
	UTEST_NOT_NULL("The truck prefab's mesh", Mesh);
	const UClass& MeshClass = *Mesh->GetClass();
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	const UE::EntityMetaData::Record::FComponentLevel* Defaults = UE::EntityMetaData::Record::GetDefaultsLevel(MeshClass);
	UTEST_NOT_NULL("The mesh class's defaults level", Defaults);
	const FEntityMetaDataComponentHeader& DefaultsHeader = Defaults->Header.GetValue();
	FEntityMetaDataRecordPath Path;
	for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : DefaultsHeader.SubObjects)
	{
		if (Path.IsEmpty() && Pair.Key.Num() == 1 && !Pair.Value.SubObjectNameChain.IsEmpty())
		{
			Path = Pair.Key;
		}
	}
	UTEST_FALSE("The mesh class has a subobject field", Path.IsEmpty());
	const FEntityMetaDataSavedComponentSubObjectEntry& DefaultsEntry = DefaultsHeader.SubObjects[Path];
	const FSoftClassPath DefaultsClass = UE::EntityMetaData::Tests::GeneratedUtils::GetSubObjectClassPath(DefaultsHeader, Path);

	// A level holding an Add entry at Path
	FTestRecordTables RecordTables;
	auto SaveLevel = [this, &MeshClass, Defaults, Path, &RecordTables](TArray<uint8>& OutHeader, TArray<uint8>& OutPayload)
	{
		UE::EntityMetaData::Record::FComponentLevel Level;
		Level.Header = Defaults->Header;
		Level.Payload = Defaults->Payload;
		SetMapKeyOperation(GetSubObjectsProperty(), Path, EOverriddenPropertyOperation::Add, Level.HeaderOverrides);
		return TestTrue(TEXT("Level saved"), UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(MeshClass, *Defaults, Level, RecordTables.Tables, OutHeader, OutPayload));
	};

	TArray<uint8> Header;
	TArray<uint8> Payload;
	if (SaveLevel(Header, Payload))
	{
		UE::EntityMetaData::Record::FComponentLevel NoExport;
		FString NoExportError;
		TestFalse(TEXT("Saved by its package, no export: unreadable"), DecodeComponentLevel(MeshClass, Header, Payload, *Defaults, FEntityMetaDataExportClasses(), NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, NoExport, &NoExportError));
		TestTrue(*FString::Printf(TEXT("Saved by its package, no export: the reason names the missing object ('%s')"), *NoExportError), NoExportError.Contains(TEXT("names an object its package does not save")));

		FEntityMetaDataExportClasses Classes;
		const FName ComponentName(TEXT("FormatTestMesh"));
		Classes.ClassesByExportKey.Add(ComponentName.ToString() + TEXT(".") + FString::JoinBy(DefaultsEntry.SubObjectNameChain, TEXT("."), [](FName Name) { return Name.ToString(); }), DefaultsClass);
		UE::EntityMetaData::Record::FComponentLevel WithExport;
		TestTrue(TEXT("Saved by its package, with its export: resolves"), DecodeComponentLevel(MeshClass, Header, Payload, *Defaults, Classes, ComponentName, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, WithExport));
		const FEntityMetaDataSavedComponentSubObjectEntry* Entry = WithExport.Header.IsSet() ? WithExport.Header.GetValue().SubObjects.Find(Path) : nullptr;
		TestTrue(TEXT("Saved by its package: the export's class, the object's name"), Entry != nullptr && UE::EntityMetaData::Tests::GeneratedUtils::GetSubObjectClassPath(WithExport.Header.GetValue(), Path) == DefaultsClass && Entry->SubObjectName == DefaultsEntry.SubObjectNameChain.Last());
	}
	return true;
}

/**
 * During a save, which objects a package saves is the save's answer (FPackageStructuredMetadataContext::IsSaved): for the package's own
 * objects the save's export set, for another package's objects the save's saveable test, never the flags alone. A component the save
 * leaves out is not in the record.
 *
 * Shown with the truck prefab's root (MakeTruckPrefabRoot) through the structured metadata hooks:
 * - save queries that leave the root's first component out: the component is not listed in the record;
 * - an instance of the prefab, in a package of its own, that deleted the template component of the same name: with every object
 *   saveable, the record holds a Remove for the template component; with a saveable test that leaves the template component out, no
 *   Remove is recorded (the template component is then not inherited).
 * A test that calls the hooks outside a save passes save queries of its own that say what is saved (Tests::Hooks::MakeSaveQueries). The instance
 * case guards that the objects of another package are answered by the save's saveable test, not by the objects' flags.
 *
 * With every value saved, the record is representable and holds the class and the paths.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatSaveExportsTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Format.SaveExports", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataFormatSaveExportsTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::Format;
	using namespace UE::EntityMetaData;

	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("FormatSaveExports"));
	verse::entity* Root = MakeTruckPrefabRoot(*this, TestContent.GetPackagePath());
	UTEST_NOT_NULL("The truck prefab", Root);
	UTEST_TRUE("The prefab's root has components", !Root->GetComponents().IsEmpty());
	const UObject* LeftOut = Root->GetComponents()[0];

	// The record the hook adds has no classes (the save writes none): they are collected for the same save, as a scan of the saved package
	// would give them
	auto Contribute = [Root](const FPackageStructuredMetadataSaveQueries& Queries, FEntityMetaDataSavedRecord& OutRecord)
	{
		UE::PackageStructuredMetadata::FBuilder Builder;
		FPackageStructuredMetadataContext Context(Root, Root->GetPackage(), Builder, Queries);
		Root->GetClass()->CallGetPackageStructuredMetadata(Context);
		if (!FindContributedRecord(Builder, *Root, OutRecord) || OutRecord.Decoded.ExportClasses.IsSet())
		{
			return false;
		}
		Record::CollectLiveExportClasses(Context, *Root, OutRecord.Decoded.ExportClasses.Emplace());
		return true;
	};
	auto ListedComponents = [this](const FEntityMetaDataSavedRecord& Record)
	{
		FEntityMetaDataSavedComponentLevelMap Map;
		TMap<FName, EOverriddenPropertyOperation> Operations;
		TestTrue(TEXT("The record's components decode"), Record::DecodeComponentsDelta(Record, {}, Map, Operations));
		TArray<FName> Names;
		Operations.GetKeys(Names);
		return Names;
	};

	FPackageStructuredMetadataSaveQueries AllSaved;
	AllSaved.IsSaved = [](const UObject*) { return true; };
	FEntityMetaDataSavedRecord Control;
	UTEST_TRUE("Every object saved: a record", Contribute(AllSaved, Control));
	TestTrue(TEXT("Every object saved: the component is listed"), ListedComponents(Control).Contains(LeftOut->GetFName()));

	FPackageStructuredMetadataSaveQueries OneLeftOut = AllSaved;
	OneLeftOut.IsSaved = [LeftOut](const UObject* Object) { return Object != LeftOut && !Object->IsIn(LeftOut); };
	FEntityMetaDataSavedRecord WithoutIt;
	UTEST_TRUE("One component left out by the save: a record", Contribute(OneLeftOut, WithoutIt));
	TestFalse(TEXT("One component left out by the save: not listed"), ListedComponents(WithoutIt).Contains(LeftOut->GetFName()));
	UTEST_TRUE("One component left out by the save: the classes of what the save writes are collected", WithoutIt.Decoded.ExportClasses.IsSet());
	TestFalse(TEXT("One component left out by the save: no class of it"), WithoutIt.Decoded.ExportClasses->ClassesByExportKey.Contains(LeftOut->GetName()));

	{
		// The tests' simulated save, which says what is saved
		const FPackageStructuredMetadataSaveQueries Simulated = UE::EntityMetaData::Tests::Hooks::MakeSaveQueries({ LeftOut });
		FEntityMetaDataSavedRecord SimulatedRecord;
		UTEST_TRUE("Simulated save: a record", Contribute(Simulated, SimulatedRecord));
		TestFalse(TEXT("Simulated save: the component the test leaves out is not listed"), ListedComponents(SimulatedRecord).Contains(LeftOut->GetFName()));
	}

	// An instance of the prefab, in a package of its own, that deleted one of the components the instance inherits from the prefab's
	// template: the template component is in another package (the prefab's), so the save's saveable test decides whether the template
	// component is inherited, and so whether the instance's removal of the component is recorded
	{
		UPackage* InstancePackage = CreatePackage(*(TestContent.GetPackagePath() / TEXT("SaveExportsInstance")));
		verse::entity* Instance = NewObject<verse::entity>(InstancePackage, Root->GetClass(), TEXT("SaveExportsInstance"), RF_Transactional);
		UTEST_NOT_NULL("The instance", Instance);
		UTEST_TRUE("The instance's archetype is the prefab's root", Instance->GetArchetype() == Root);
		const verse::component* TemplateComponent = Root->GetComponents()[0];
		verse::component* InstanceComponent = nullptr;
		for (TNonNullPtr<verse::component> Component : Instance->GetComponents())
		{
			InstanceComponent = Component->GetFName() == TemplateComponent->GetFName() ? Component.Get() : InstanceComponent;
		}
		UTEST_NOT_NULL("The instance has the template component", InstanceComponent);
		UTEST_TRUE("The instance deletes it", UE::SceneGraphAPI::RemoveComponent(Instance, InstanceComponent));

		// Decoded over the template's component names, as a reader decodes the record over what the prefab's level gives: a removal of a
		// name not inherited is dropped
		TArray<FName> TemplateNames;
		for (TNonNullPtr<verse::component> Component : Root->GetComponents())
		{
			TemplateNames.Add(Component->GetFName());
		}
		auto ContributeInstance = [Instance, &TemplateNames](const FPackageStructuredMetadataSaveQueries& Queries, TMap<FName, EOverriddenPropertyOperation>& OutOperations)
		{
			UE::PackageStructuredMetadata::FBuilder Builder;
			FPackageStructuredMetadataContext Context(Instance, Instance->GetPackage(), Builder, Queries);
			Instance->GetClass()->CallGetPackageStructuredMetadata(Context);
			FEntityMetaDataSavedRecord Record;
			FEntityMetaDataSavedComponentLevelMap Map;
			return FindContributedRecord(Builder, *Instance, Record) && Record::DecodeComponentsDelta(Record, TemplateNames, Map, OutOperations);
		};
		TMap<FName, EOverriddenPropertyOperation> Saveable;
		UTEST_TRUE("Template component saveable: a record", ContributeInstance(AllSaved, Saveable));
		const EOverriddenPropertyOperation* Removed = Saveable.Find(TemplateComponent->GetFName());
		TestTrue(TEXT("Template component saveable: its removal is recorded"), Removed != nullptr && *Removed == EOverriddenPropertyOperation::Remove);

		FPackageStructuredMetadataSaveQueries TemplateLeftOut = AllSaved;
		TemplateLeftOut.IsSaved = [TemplateComponent](const UObject* Object) { return Object != TemplateComponent && !Object->IsIn(TemplateComponent); };
		TMap<FName, EOverriddenPropertyOperation> NotSaveable;
		UTEST_TRUE("Template component left out by the saveable test: a record", ContributeInstance(TemplateLeftOut, NotSaveable));
		TestFalse(TEXT("Template component left out by the saveable test: no removal of it"), NotSaveable.Contains(TemplateComponent->GetFName()));
	}

	// Every value saved: a representable record with its class and its asset paths
	TestFalse(TEXT("Every value saved: the record is representable"), Control.bNotRepresentable);
	TestTrue(TEXT("Every value saved: the record names its class"), Control.ClassPath == FTopLevelAssetPath(Root->GetClass()));
	TestFalse(TEXT("Every value saved: no null asset path"), Control.AssetPathTable.ContainsByPredicate([](const FSoftObjectPath& Path) { return Path.IsNull(); }));
	return true;
}

/**
 * A record's RemovedEntities and ComponentsReplacingInherited are saved inside its bytes (FEntityMetaDataSavedRecord::NameLists), never as name
 * fields: every name is written as an index into the record's names, and PrepareLoadedRecord reads both lists back.
 *
 * Shown with a record whose RemovedEntities is [Trailer, Ladder] and whose ComponentsReplacingInherited is [Body]:
 *   - the record's names hold Trailer, Ladder and Body;
 *   - a copy holding only what is saved (both lists emptied, as a record read from a package has them) reads back the same lists;
 *   - both lists empty: no bytes;
 *   - both lists empty and the owned entities array overridden whole (Decoded.bOwnedEntitiesWhole): bytes, and the flag reads back; the
 *     record with the two lists reads the flag back false;
 *   - bytes of another format: PrepareLoadedRecord refuses the record.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatNameListsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Format.NameListsInBytes", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataFormatNameListsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Generated;

	const FName Trailer(TEXT("Trailer"));
	const FName Ladder(TEXT("Ladder"));
	const FName Body(TEXT("Body"));
	FEntityMetaDataSavedRecord Record;
	Record.FormatVersion = FEntityMetaDataSavedRecord::CurrentFormatVersion;
	Record.Decoded.RemovedEntities = { Trailer, Ladder };
	Record.Decoded.ComponentsReplacingInherited = { Body };
	{
		UE::EntityMetaData::Record::FRecordTables Tables = UE::EntityMetaData::Record::FRecordTables::ForWriting(Record.NameTable, Record.AssetPathTable);
		UTEST_TRUE("The lists are written", UE::EntityMetaData::Record::EncodeRecordNameLists(Record, Record.NameLists.Bytes, Tables));
	}
	UTEST_FALSE("The lists have bytes", Record.NameLists.IsEmpty());
	TestTrue(TEXT("The record's names hold every name of the lists"), Record.NameTable.Contains(Trailer) && Record.NameTable.Contains(Ladder) && Record.NameTable.Contains(Body));

	FEntityMetaDataSavedRecord Loaded = Record;
	Loaded.Decoded.RemovedEntities.Reset();
	Loaded.Decoded.ComponentsReplacingInherited.Reset();
	UTEST_TRUE("The record is prepared", UE::EntityMetaData::Record::PrepareLoadedRecord(Loaded));
	TestTrue(TEXT("RemovedEntities read back"), Loaded.Decoded.RemovedEntities == Record.Decoded.RemovedEntities);
	TestTrue(TEXT("ComponentsReplacingInherited read back"), Loaded.Decoded.ComponentsReplacingInherited == Record.Decoded.ComponentsReplacingInherited);

	FEntityMetaDataSavedRecord Empty;
	{
		UE::EntityMetaData::Record::FRecordTables Tables = UE::EntityMetaData::Record::FRecordTables::ForWriting(Empty.NameTable, Empty.AssetPathTable);
		UTEST_TRUE("Empty lists are written", UE::EntityMetaData::Record::EncodeRecordNameLists(Empty, Empty.NameLists.Bytes, Tables));
	}
	TestTrue(TEXT("Empty lists: no bytes"), Empty.NameLists.IsEmpty());
	TestFalse(TEXT("The record with the two lists reads the flag back false"), Loaded.Decoded.bOwnedEntitiesWhole);

	FEntityMetaDataSavedRecord Whole;
	Whole.FormatVersion = FEntityMetaDataSavedRecord::CurrentFormatVersion;
	Whole.Decoded.bOwnedEntitiesWhole = true;
	{
		UE::EntityMetaData::Record::FRecordTables Tables = UE::EntityMetaData::Record::FRecordTables::ForWriting(Whole.NameTable, Whole.AssetPathTable);
		UTEST_TRUE("The flag alone is written", UE::EntityMetaData::Record::EncodeRecordNameLists(Whole, Whole.NameLists.Bytes, Tables));
	}
	UTEST_FALSE("The flag alone: bytes", Whole.NameLists.IsEmpty());
	TestEqual(TEXT("The flag alone: the one format byte"), int32(Whole.NameLists.Bytes[0]), 1);
	FEntityMetaDataSavedRecord WholeLoaded = Whole;
	WholeLoaded.Decoded.bOwnedEntitiesWhole = false;
	UTEST_TRUE("The record with the flag is prepared", UE::EntityMetaData::Record::PrepareLoadedRecord(WholeLoaded));
	TestTrue(TEXT("The flag reads back"), WholeLoaded.Decoded.bOwnedEntitiesWhole);
	TestTrue(TEXT("The flag alone: both lists read back empty"), WholeLoaded.Decoded.RemovedEntities.IsEmpty() && WholeLoaded.Decoded.ComponentsReplacingInherited.IsEmpty());

	// The first byte is the format of the name lists
	FEntityMetaDataSavedRecord OtherFormat = Record;
	OtherFormat.NameLists.Bytes[0] = 0xFF;
	OtherFormat.Decoded.RemovedEntities.Reset();
	OtherFormat.Decoded.ComponentsReplacingInherited.Reset();
	FString OtherFormatError;
	TestFalse(TEXT("Name lists of another format: the record is refused"), UE::EntityMetaData::Record::PrepareLoadedRecord(OtherFormat, &OtherFormatError));
	TestTrue(*FString::Printf(TEXT("Name lists of another format: the reason names the format ('%s')"), *OtherFormatError), OtherFormatError.Contains(TEXT("record name lists are in format")));
	return true;
}

/**
 * Save queries with their function left unset are refused loudly: FPackageStructuredMetadataContext ensures that IsSaved is set (unset, it
 * would answer false for everything). The ensure fires once per session: this test expects the ensure the first time the test runs in the
 * session, and ignores its absence after.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatSaveQueriesAllSetTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Format.SaveQueriesAllSet", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataFormatSaveQueriesAllSetTest::RunTest(const FString& Parameters)
{
	FPackageStructuredMetadataSaveQueries Partial;
	UE::PackageStructuredMetadata::FBuilder Builder;
	{
		UE::EntityMetaData::Tests::FExpectedEnsureScope ExpectedEnsure(*this, TEXT("FPackageStructuredMetadataSaveQueries passed with IsSaved unset"));
		const FPackageStructuredMetadataContext Context(GetTransientPackage(), GetTransientPackage(), Builder, Partial);
		// The ensure fires once per editor session (ensureMsgf): required the first time this test runs in the session, not after
		static bool bEnsureExpected = true;
		if (bEnsureExpected)
		{
			TestTrue(TEXT("The first run in the session meets the ensure"), ExpectedEnsure.GetCount() > 0);
		}
		else
		{
			AddInfo(TEXT("The ensure was reported by an earlier run in this editor session: this run checks only that the unset function answers false."));
		}
		bEnsureExpected = false;
		TestFalse(TEXT("The unset function answers false"), Context.IsSaved(GetTransientPackage()));
	}

	// Complete queries: no ensure
	FPackageStructuredMetadataSaveQueries Complete = Partial;
	Complete.IsSaved = [](const UObject*) { return true; };
	const FPackageStructuredMetadataContext CompleteContext(GetTransientPackage(), GetTransientPackage(), Builder, Complete);
	TestTrue(TEXT("Complete queries answer"), CompleteContext.IsSaved(GetTransientPackage()));
	return true;
}

/**
 * Every name a record's bytes use is written as an index into the record's names, whatever the name is used for, including the names only
 * the bytes' own schema uses; the record resolves from them.
 *
 * Shown with the truck prefab's root (MakeTruckPrefabRoot) through the structured metadata hooks, with the tests' simulated save
 * (Tests::Hooks::MakeSaveQueries): the record's names are not empty and hold the component map's field name "Components" (a name only the
 * bytes' schema uses), and the record resolves to its components.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatNamesInRecordTableTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Format.NamesInTheRecordTable", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataFormatNamesInRecordTableTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::Format;
	using namespace UE::EntityMetaData;

	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("FormatNamesHeld"));
	verse::entity* Root = MakeTruckPrefabRoot(*this, TestContent.GetPackagePath());
	UTEST_NOT_NULL("The truck prefab", Root);

	// The record the hook adds has no classes (the save writes none): they are collected for the same save, as a scan of the saved package
	// would give them
	auto Contribute = [Root](const FPackageStructuredMetadataSaveQueries& Queries, FEntityMetaDataSavedRecord& OutRecord)
	{
		UE::PackageStructuredMetadata::FBuilder Builder;
		FPackageStructuredMetadataContext Context(Root, Root->GetPackage(), Builder, Queries);
		Root->GetClass()->CallGetPackageStructuredMetadata(Context);
		if (!FindContributedRecord(Builder, *Root, OutRecord) || OutRecord.Decoded.ExportClasses.IsSet())
		{
			return false;
		}
		Record::CollectLiveExportClasses(Context, *Root, OutRecord.Decoded.ExportClasses.Emplace());
		return true;
	};
	const FPackageStructuredMetadataSaveQueries Simulated = UE::EntityMetaData::Tests::Hooks::MakeSaveQueries();
	FEntityMetaDataSavedRecord Record;
	UTEST_TRUE("Simulated save: a record", Contribute(Simulated, Record));
	AddInfo(FString::Printf(TEXT("%d names in the record's names."), Record.NameTable.Num()));
	TestTrue(TEXT("Names are written by index"), !Record.NameTable.IsEmpty());
	TestTrue(TEXT("The schema's own names are written by index"), Record.NameTable.Contains(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentLevelMap, Components)));
	FEntityMetaDataComposedRecord Composed;
	Compose::ComposeEntityRecordLevel(nullptr, Record, Composed, /*bPrefabLevel*/ true);
	TestTrue(TEXT("The record resolves"), Composed.UncomposedComponents.IsEmpty() && !Composed.bComponentListUnknown && !Composed.Components.IsEmpty());
	return true;
}

/**
 * A record of another format version is ignored: the record's entity is flagged MetaDataUnreadable (Unavailable for the readers) until the
 * entity's package is saved again.
 *
 * Shown with a map holding one entity FormatVersion_Entity, saved with the entity's record written in another version: neither a read of
 * the package's file nor the world metadata (which reads the file after the save) holds a record for FormatVersion_Entity, and the world
 * metadata flags FormatVersion_Entity MetaDataUnreadable. Saved again in the current version: the file and the world metadata both hold
 * the record, and the flag is gone. The same for a prefab instance: the sub-check OtherFormatVersionInstance of Parity.Guards.InstanceFaults.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatVersionTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Format.OtherVersionIgnored", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataFormatVersionTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::Format;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("FormatVersion"));
	const FString MapPath = TestContent.GetPackagePath() / FString::Printf(TEXT("FormatVersion_Map_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(TEXT("FormatVersion_Entity")));
	UTEST_NOT_NULL("Entity placed", Entity);
	const FSoftObjectPath EntityPath(Entity);
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata", WorldMetaData);

	// Records of the entity in a read of its package's file, and in the world metadata
	auto CountRecords = [Entity, World, WorldMetaData, &EntityPath](int32& OutInFile, int32& OutInWorld, bool& bOutFlagged)
	{
		const UPackage* Package = Entity->GetPackage();
		const FString Extension = Package == World->GetPackage() ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension();
		UE::EntityMetaData::FPackageContents Contents;
		UE::EntityMetaData::ReadPackageContents(FPackageName::LongPackageNameToFilename(Package->GetName(), Extension), Package->GetFName(), UE::EntityMetaData::FScanOptions(), Contents);
		OutInFile = 0;
		for (const UE::EntityMetaData::FPackageEntity& Read : Contents.Entities)
		{
			for (const UE::EntityMetaData::FPackageMetadataStruct& MetadataStruct : Read.Metadata)
			{
				OutInFile += Read.Path == EntityPath && MetadataStruct.Value.GetScriptStruct() == FEntityMetaDataSavedRecord::StaticStruct() ? 1 : 0;
			}
		}
		const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		const UE::EntityMetaData::FEntityMetaDataId Id = Store.FindEntity(EntityPath);
		OutInWorld = 0;
		if (Store.IsValid(Id))
		{
			for (const UE::EntityMetaData::FMetadataRef& Ref : Store.GetMetadataRefs(Id))
			{
				OutInWorld += Store.GetMetadataStruct(Ref) == FEntityMetaDataSavedRecord::StaticStruct() ? 1 : 0;
			}
		}
		bOutFlagged = Store.IsValid(Id) && EnumHasAnyFlags(Store.GetEntityIssues(Id), UE::EntityMetaData::EIssue::MetaDataUnreadable);
	};

	ON_SCOPE_EXIT
	{
		UE::EntityMetaData::Tests::Hooks::SetWrittenFormatVersion(INDEX_NONE);
	};
	UE::EntityMetaData::Tests::Hooks::SetWrittenFormatVersion(FEntityMetaDataSavedRecord::CurrentFormatVersion + 1);
	UTEST_TRUE("Map saved with records of another version", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	UE::EntityMetaData::Tests::Hooks::SetWrittenFormatVersion(INDEX_NONE);
	World = GEditor->GetEditorWorldContext().World();
	int32 InFile = INDEX_NONE;
	int32 InWorld = INDEX_NONE;
	bool bFlagged = false;
	CountRecords(InFile, InWorld, bFlagged);
	TestEqual(TEXT("Another version: a read of the file ignores the record"), InFile, 0);
	TestEqual(TEXT("Another version: the world metadata holds no record"), InWorld, 0);
	TestTrue(TEXT("Another version: the world metadata flags the entity MetaDataUnreadable"), bFlagged);

	Entity->MarkPackageDirty();
	UTEST_TRUE("Saved again in the current version", UEditorLoadingAndSavingUtils::SavePackages({ Entity->GetPackage() }, /*bOnlyDirty*/ false));
	CountRecords(InFile, InWorld, bFlagged);
	TestEqual(TEXT("Current version: the file holds the record"), InFile, 1);
	TestFalse(TEXT("Current version: the entity is no longer flagged"), bFlagged);
	TestEqual(TEXT("Current version: the world metadata holds the record"), InWorld, 1);
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * GetMeshAssetPathFromRecord reads the mesh path from the component class's default mesh wrapper without loading the mesh. Shown with the
 * first mesh component class found whose mesh is not in memory: the path is given, the mesh stays unloaded; loading the mesh then gives
 * the same path. Before that, what reading builds for the class from scratch (the class's record rules, MakeMeshComponentRecordRules, through
 * GetRecordedProperties, and the class's defaults level with every generated struct the defaults level uses) loads nothing either.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatMeshPathTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Format.MeshAssetPathLoadsNothing", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataFormatMeshPathTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::Format;

	for (TObjectIterator<UClass> It; It; ++It)
	{
		UClass* Class = *It;
		if (!Class->IsChildOf<verse::mesh_component>() || Class->HasAnyClassFlags(CLASS_Abstract | CLASS_NewerVersionExists | CLASS_Deprecated) || Class->GetName().StartsWith(TEXT("SKEL_")) || Class->GetName().StartsWith(TEXT("REINST_")))
		{
			continue;
		}
		const verse::mesh_component* Defaults = Cast<verse::mesh_component>(Class->GetDefaultObject());
		if (Defaults == nullptr || !Defaults->Mesh.Get().IsInitialized())
		{
			continue;
		}
		const FSoftObjectPath Expected = UE::EntityMetaData::Record::GetEffectiveAssetPath(Defaults->Mesh.Get().Get());
		if (Expected.IsNull() || Expected.ResolveObject() != nullptr || !FPackageName::DoesPackageExist(Expected.GetLongPackageName()))
		{
			continue;
		}

		// What reading builds for the class, made again from scratch: its record rules and generated structs
		UE::EntityMetaData::Tests::Hooks::NotifyComponentRecordRulesChanged();
		const TArray<const FProperty*> Recorded = GetRecordedProperties(*Class);
		TestNull(TEXT("Building the class's recorded properties (its record rules) loads nothing"), Expected.ResolveObject());
		{
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			TestNotNull(TEXT("The class's defaults level"), UE::EntityMetaData::Record::GetDefaultsLevel(*Class));
		}
		TestNull(TEXT("Making the class's defaults level and its generated structs loads nothing"), Expected.ResolveObject());
		AddInfo(FString::Printf(TEXT("%s: %d recorded properties."), *Class->GetName(), Recorded.Num()));

		FEntityMetaDataComposedRecord Composed;
		FEntityMetaDataComposedComponent& Component = Composed.Components.Add(TEXT("FormatTestMesh"));
		Component.ClassPath = FTopLevelAssetPath(Class);
		Component.Class = Class;
		const FSoftObjectPath Path = UE::EntityMetaData::Read::GetMeshAssetPathFromRecord(Composed);
		AddInfo(FString::Printf(TEXT("%s: mesh '%s', not in memory."), *Class->GetName(), *Expected.ToString()));
		TestEqual(TEXT("The mesh path"), Path.ToString(), Expected.ToString());
		TestNull(TEXT("Reading the mesh path loads nothing"), Expected.ResolveObject());
		TestEqual(TEXT("The path names the mesh loading gives"), FSoftObjectPath(Defaults->GetUEAsset()).ToString(), Path.ToString());
		return true;
	}
	AddError(TEXT("No mesh component class whose mesh is not in memory was found: the engine's shape mesh components (VerseEngineAssets) are expected to be one"));
	return false;
}

/**
 * Record bytes whose element count was corrupted in place are refused cleanly: the read fails, with no allocation sized by the count and no
 * crash.
 *
 * Shown on three counts, each set to a huge value (0x7FFFFFFF) and to a negative one (-1) in otherwise valid bytes:
 *   - the custom versions count of the versions header leading the bytes EncodeStructDelta writes (Record::FStructDeltaHeader: the format
 *     byte, three int32 versions, then the custom versions array), in the components delta of a record of one added component: the valid
 *     bytes decode (DecodeStructDelta), the corrupted ones do not;
 *   - the RemovedEntities count of the record name lists (EncodeRecordNameLists: the format byte, then the RemovedEntities array), of a
 *     record removing Trailer and Ladder: the valid bytes read back (DecodeRecordNameLists), the corrupted ones do not;
 *   - the byte count leading a block of record bytes (FEntityMetaDataBytes::Serialize) of the 4 bytes 1, 2, 3, 4: the valid block reads back,
 *     the corrupted ones, and a count of 5 (one past the end), set the reader in error and read no bytes.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataFormatCorruptCountsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Format.CorruptCountsRefused", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataFormatCorruptCountsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	// The reads of corrupted bytes may report them; what is checked is that they fail
	AddExpectedMessagePlain(TEXT("Entity metadata:"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	auto ReadCount = [](const TArray<uint8>& InBytes, int32 InOffset) -> int32
	{
		int32 Count = 0;
		if (InBytes.Num() >= InOffset + int32(sizeof(int32)))
		{
			FMemory::Memcpy(&Count, InBytes.GetData() + InOffset, sizeof(int32));
		}
		return Count;
	};
	auto WithCount = [](const TArray<uint8>& InBytes, int32 InOffset, int32 InCount) -> TArray<uint8>
	{
		TArray<uint8> Corrupted = InBytes;
		FMemory::Memcpy(Corrupted.GetData() + InOffset, &InCount, sizeof(int32));
		return Corrupted;
	};
	const int32 Corruptions[] = { MAX_int32, -1 };

	// The versions header's custom versions count
	{
		const FName ComponentName(TEXT("FormatCorruptTest_Component"));
		UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables RecordTables;
		FEntityMetaDataSavedComponentLevelMap InheritedMap;
		FEntityMetaDataSavedComponentLevelMap Map;
		Map.Components.Add(ComponentName);
		FOverriddenPropertySet MapOverrides;
		FOverriddenPropertyNode& MapRoot = MapOverrides.GetRootOverriddenPropertyNode();
		MapRoot.SetOperation(EOverriddenPropertyOperation::Modified);
		const FMapProperty* MapProperty = CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentLevelMap::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentLevelMap, Components)));
		FOverriddenPropertyNode* MapNode = MapOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, MapRoot, FOverriddenPropertyNodeID(MapProperty));
		MapOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Add, *MapNode, FOverriddenPropertyNodeID::FromMapKey(MapProperty->KeyProp, &ComponentName));
		TArray<uint8> Bytes;
		UTEST_TRUE("The components delta was written", Record::EncodeStructDelta(*FEntityMetaDataSavedComponentLevelMap::StaticStruct(), &Map, &InheritedMap, MapOverrides, RecordTables.Tables, Bytes));
		const Record::FRecordTables ReadTables(TConstArrayView<FName>(RecordTables.NameTable), TConstArrayView<FSoftObjectPath>(RecordTables.AssetPathTable));
		auto Decode = [&ReadTables, &InheritedMap](const TArray<uint8>& InBytes)
		{
			FEntityMetaDataSavedComponentLevelMap Out;
			FOverriddenPropertySet Overrides;
			return Record::DecodeStructDelta(*FEntityMetaDataSavedComponentLevelMap::StaticStruct(), &InheritedMap, InBytes, ReadTables, &Out, Overrides);
		};
		UTEST_TRUE("Valid bytes decode", Decode(Bytes));

		// The count follows the format byte and the three int32 versions
		const int32 CountOffset = int32(sizeof(uint8) + 3 * sizeof(int32));
		Record::FStructDeltaHeader Header;
		{
			FMemoryReaderView Reader(MakeMemoryView(Bytes.GetData(), Bytes.Num()), /*bIsPersistent*/ true);
			Record::SerializeStructDeltaHeader(Reader, Header);
		}
		UTEST_EQUAL("The custom versions count is where the test overwrites it (premise)", ReadCount(Bytes, CountOffset), Header.CustomVersions.GetAllVersions().Num());
		for (const int32 Corruption : Corruptions)
		{
			TestFalse(*FString::Printf(TEXT("Custom versions count %d: the bytes are refused"), Corruption), Decode(WithCount(Bytes, CountOffset, Corruption)));
		}
	}

	// The name lists' RemovedEntities count
	{
		FEntityMetaDataSavedRecord NameListsRecord;
		NameListsRecord.FormatVersion = FEntityMetaDataSavedRecord::CurrentFormatVersion;
		NameListsRecord.Decoded.RemovedEntities = { FName(TEXT("Trailer")), FName(TEXT("Ladder")) };
		{
			Record::FRecordTables Tables = Record::FRecordTables::ForWriting(NameListsRecord.NameTable, NameListsRecord.AssetPathTable);
			UTEST_TRUE("The name lists were written", Record::EncodeRecordNameLists(NameListsRecord, NameListsRecord.NameLists.Bytes, Tables));
		}
		const TArray<uint8>& Bytes = NameListsRecord.NameLists.Bytes;
		const Record::FRecordTables ReadTables(TConstArrayView<FName>(NameListsRecord.NameTable), TConstArrayView<FSoftObjectPath>(NameListsRecord.AssetPathTable));
		auto Decode = [&ReadTables](const TArray<uint8>& InBytes)
		{
			TArray<FName> Removed;
			TArray<FName> Replacing;
			return Record::DecodeRecordNameLists(InBytes, ReadTables, Removed, Replacing);
		};
		UTEST_TRUE("Valid name lists read back", Decode(Bytes));

		// The count follows the format byte
		const int32 CountOffset = int32(sizeof(uint8));
		UTEST_EQUAL("The RemovedEntities count is where the test overwrites it (premise)", ReadCount(Bytes, CountOffset), 2);
		for (const int32 Corruption : Corruptions)
		{
			TestFalse(*FString::Printf(TEXT("RemovedEntities count %d: the name lists are refused"), Corruption), Decode(WithCount(Bytes, CountOffset, Corruption)));
		}
	}

	// The byte count of a block of record bytes (FEntityMetaDataBytes::Serialize: the count, then the bytes)
	{
		FEntityMetaDataBytes Block;
		Block = TArray<uint8>{ 1, 2, 3, 4 };
		TArray<uint8> Blob;
		{
			FMemoryWriter Writer(Blob, /*bIsPersistent*/ true);
			Block.Serialize(Writer);
		}
		auto ReadBlock = [](const TArray<uint8>& InBlob, FEntityMetaDataBytes& OutBlock)
		{
			FMemoryReader Reader(InBlob, /*bIsPersistent*/ true);
			OutBlock.Serialize(Reader);
			return !Reader.IsError();
		};
		FEntityMetaDataBytes ValidRead;
		UTEST_TRUE("A valid block reads back", ReadBlock(Blob, ValidRead));
		TestTrue(TEXT("A valid block reads back: the same bytes"), ValidRead == Block);

		// The count leads the block
		UTEST_EQUAL("The byte count is where the test overwrites it (premise)", ReadCount(Blob, 0), 4);
		for (const int32 Corruption : Corruptions)
		{
			FEntityMetaDataBytes CorruptRead;
			TestFalse(*FString::Printf(TEXT("Byte count %d: the block is refused"), Corruption), ReadBlock(WithCount(Blob, 0, Corruption), CorruptRead));
			TestTrue(*FString::Printf(TEXT("Byte count %d: no bytes read"), Corruption), CorruptRead.IsEmpty());
		}
		// One byte more than the block holds: refused too
		FEntityMetaDataBytes OverRead;
		TestFalse(TEXT("Byte count one past the end: the block is refused"), ReadBlock(WithCount(Blob, 0, 5), OverRead));
		TestTrue(TEXT("Byte count one past the end: no bytes read"), OverRead.IsEmpty());
	}
	return true;
}

/*
 * Captures of a component whose array element has a name so long that the element's segment "Field[Element]" reaches the FName length
 * limit (NAME_SIZE, 1024 characters): with no recorded property the save still lists the element's values under their real paths; with the
 * array recorded the level reads not representable. Neither makes one name of a path.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not
 * enabled): an entity with an entity_metadata_nested_holder_component H, whose first Details element is renamed to 1023 characters.
 */

namespace UE::EntityMetaData::Tests::LongPaths
{

/** The live (not reinstanced away) class whose name ends with "-" InName: Verse prefixes the content subfolder ("<Folder>-<name>"). */
static UClass* FindNestedTestClass(const TCHAR* InName)
{
	return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(InName);
}

/** The first element of the array of subobjects InField of InOwner; null when it is empty. */
static UObject* GetFirstElement(const FArrayProperty& InField, UObject& InOwner)
{
	const FObjectPropertyBase* Inner = CastField<FObjectPropertyBase>(InField.Inner);
	FScriptArrayHelper Array(&InField, InField.ContainerPtrToValuePtr<void>(&InOwner));
	return Inner != nullptr && Array.Num() > 0 ? Inner->GetObjectPropertyValue(Array.GetRawPtr(0)) : nullptr;
}

/** A holder H on a new entity, its first Details element renamed to InElementName; null when the test types are missing. */
static verse::component* MakeHolder(UClass& InHolderClass, const FArrayProperty& InDetailsField, FName InElementName, verse::entity*& OutEntity, UObject*& OutElement)
{
	OutEntity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
	verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(&InHolderClass, TEXT("H"), *OutEntity);
	OutElement = Holder != nullptr ? GetFirstElement(InDetailsField, *Holder) : nullptr;
	if (OutElement == nullptr || !OutElement->Rename(*InElementName.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional))
	{
		return nullptr;
	}
	return Holder;
}

} // namespace UE::EntityMetaData::Tests::LongPaths

/**
 * Overridden whole with no recorded property, H saves every value; the element's values are listed (UnrecordedSavedValues) under the
 * element's real path text, "<Details>[<1023 characters>].<Noise>", 1050 characters and more, as the hash of that text.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataLongPathsUnrecordedElementTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.LongPaths.UnrecordedElement", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataLongPathsUnrecordedElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::LongPaths;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindNestedTestClass(TEXT("entity_metadata_nested_detail"));
	UTEST_NOT_NULL("The nested holder test type", HolderClass);
	UTEST_NOT_NULL("The nested detail test type", DetailClass);
	const FArrayProperty* DetailsField = CastField<FArrayProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Details")));
	const FProperty* NoiseField = UE::EntityMetaData::Tests::Utils::FindByVerseName(DetailClass, TEXT("Noise"));
	UTEST_NOT_NULL("The holder test type has Details", DetailsField);
	UTEST_NOT_NULL("The detail test type has Noise", NoiseField);
	UTEST_NULL("The holder has no rules outside a test", Rules::FindComponentRecordRulesClass(*HolderClass));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules([]() -> const UClass* { return FindNestedTestClass(TEXT("entity_metadata_nested_holder_component")); }, [](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject&, const FProperty&) { return false; };
		return RecordRules;
	});

	const FName LongName(*FString::ChrN(1023, TEXT('E')));
	verse::entity* Entity = nullptr;
	UObject* Element = nullptr;
	verse::component* Holder = MakeHolder(*HolderClass, *DetailsField, LongName, Entity, Element);
	UTEST_NOT_NULL("The holder, its first element renamed to 1023 characters", Holder);
	FOverridableManager::Get().RestoreOverrideOperation(Holder, EOverriddenPropertyOperation::Replace, /*bNeedsSubobjectTemplateInstantiation*/ false);

	const FMetaDataUseScope UseScope;
	Tests::Hooks::FSimulatedSave Save(Entity);
	Record::FComponentLevel Level;
	UTEST_TRUE("Captured", Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level));
	UTEST_TRUE("The level has a header", Level.Header.IsSet());

	TStringBuilder<2048> Text;
	Text << DetailsField->GetName() << TEXT('[') << LongName.ToString() << TEXT("].") << NoiseField->GetName();
	TestTrue(TEXT("The element's value path is longer than any name"), Text.Len() >= NAME_SIZE);
	TestTrue(TEXT("Its hash is listed: the text was hashed whole"), Level.Header->UnrecordedSavedValues.Contains(Generated::HashPropertyPath(Text.ToView())));
	return true;
}

/**
 * With the array recorded, the element's segment cannot name its generated struct field: H's level reads not representable, the element
 * has no header entry, and the payload struct is made without it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataLongPathsRecordedElementTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.LongPaths.RecordedElement", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataLongPathsRecordedElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::LongPaths;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UTEST_NOT_NULL("The nested test type entity_metadata_nested_holder_component", HolderClass);
	const FArrayProperty* DetailsField = CastField<FArrayProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Details")));
	UTEST_NOT_NULL("The holder has Details", DetailsField);
	UTEST_NULL("The holder has no rules outside a test", Rules::FindComponentRecordRulesClass(*HolderClass));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules([]() -> const UClass* { return FindNestedTestClass(TEXT("entity_metadata_nested_holder_component")); }, [](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return Property.HasAnyPropertyFlags(CPF_Edit) && Property.GetOwnerClass() != nullptr && Property.GetOwnerClass()->GetName().Contains(TEXT("entity_metadata_nested_")); };
		return RecordRules;
	});

	const FName LongName(*FString::ChrN(1023, TEXT('E')));
	verse::entity* Entity = nullptr;
	UObject* Element = nullptr;
	verse::component* Holder = MakeHolder(*HolderClass, *DetailsField, LongName, Entity, Element);
	UTEST_NOT_NULL("The holder, its first element renamed to 1023 characters", Holder);

	AddExpectedMessagePlain(TEXT("cannot name a record field"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
	const FMetaDataUseScope UseScope;
	Tests::Hooks::FSimulatedSave Save(Entity);
	Record::FComponentLevel Level;
	Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level);
	TestTrue(TEXT("The level is not representable"), Level.bNotRepresentable);
	const FEntityMetaDataRecordPath ElementPath = FEntityMetaDataRecordPath().Join(DetailsField->GetFName(), LongName);
	TestFalse(TEXT("The element has no header entry"), Level.Header.IsSet() && Level.Header->SubObjects.Contains(ElementPath));
	TestTrue(TEXT("The payload struct is made without it"), Level.Payload.IsValid());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
