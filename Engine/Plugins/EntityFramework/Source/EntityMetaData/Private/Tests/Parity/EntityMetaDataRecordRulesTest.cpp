// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Component.h"
#include "EntityMetaDataStore.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "MetaData/Rules/EntityMetaDataPayloadMapping.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "MetaData/Compose/EntityMetaDataComposeEntityRecordLevel.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Record/EntityMetaDataComponentLevelCodec.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Tests/EntityMetaDataSimulatedSave.h"
#include "MetaData/Write/EntityMetaDataCaptureComponentLevel.h"
#include "MeshEntityComponent.h"
#include "MetaData/Read/TransformComponentMetaData.h"
#include "TransformEntityComponent.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "Serialization/StructuredArchiveAdapters.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/CoreRedirects.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/UObjectIterator.h"
#include "Assets/AssetTypes.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "EntityMetaDataPackageScan.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "Misc/Paths.h"
#include "SceneGraphUtil.h"
#include "TransformElements.h"
#include "UObject/Linker.h"
#include "UObject/UObjectHash.h"

namespace UE::EntityMetaData::Tests::RecordRulesChange
{

using namespace UE::EntityMetaData::Generated;

static const TCHAR* const MeshClassPath = TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube");

/**
 * Whether the level InHeader saved a value the record rules started recording only after the save (CollectStaleFields): then it is stale.
 */
static bool HasValuesRecordedSinceSaved(const UClass& InComponentClass, const FEntityMetaDataComponentHeader* InHeader)
{
	TArray<FEntityMetaDataRecordPath> Paths;
	return Compose::CollectStaleFields(InComponentClass, InHeader, Paths);
}

/**
 * The property the test's rules leave out of what the mesh component's rules record (None: none), so the test has an unrecorded bool
 * whatever the mesh component's rules record.
 */
static FName& GetLeftOutProperty()
{
	static FName LeftOut;
	return LeftOut;
}

/**
 * Makes the rules of the mesh class record one more property (None: none): real rules registered on BasicShapes_cube, the mesh
 * component's own plus that property and without the left out one (SetExtraRecordedPropertyRules), which win over the mesh component's
 * as the nearer class. Recording the left out property stops leaving it out.
 */
static void SetExtraRecordedProperty(FName InName)
{
	const UClass* MeshClass = LoadObject<UClass>(nullptr, MeshClassPath);
	const FName LeftOut = InName == GetLeftOutProperty() ? FName() : GetLeftOutProperty();
	UE::EntityMetaData::Tests::GeneratedUtils::SetExtraRecordedPropertyRules(InName.IsNone() && LeftOut.IsNone() ? nullptr : MeshClass, InName, LeftOut);
}

/** Marks InProperty of InOutObject overridden, as the details panel records an edit: an object with overridable serialization saves only those. */
static void MarkOverridden(const FProperty& InProperty, UObject& InOutObject)
{
	const FPropertyVisitorPath Path{ FPropertyVisitorInfo(&InProperty) };
	FOverridableManager::Get().PreOverrideProperty(&InOutObject, Path, EPropertyChangeType::ValueSet);
	FOverridableManager::Get().PostOverrideProperty(&InOutObject, Path, EPropertyChangeType::ValueSet);
}

/** What loading gives: a new object of InClass reading the tagged properties InObject saves, as the text of InProperty. */
static FString LoadAsObject(UClass& InClass, UObject& InObject, const FProperty& InProperty)
{
	TArray<uint8> Tagged;
	{
		FObjectWriter Writer(Tagged);
		FStructuredArchiveFromArchive StructuredWriter(Writer);
		InClass.SerializeTaggedProperties(StructuredWriter.GetSlot(), reinterpret_cast<uint8*>(&InObject), &InClass, reinterpret_cast<uint8*>(InClass.GetDefaultObject()));
	}
	UObject* Loaded = NewObject<UObject>(GetTransientPackage(), &InClass, NAME_None, RF_Transient);
	{
		FObjectReader Reader(Tagged);
		FStructuredArchiveFromArchive StructuredReader(Reader);
		InClass.SerializeTaggedProperties(StructuredReader.GetSlot(), reinterpret_cast<uint8*>(Loaded), &InClass, reinterpret_cast<uint8*>(InClass.GetDefaultObject()));
	}
	FString Text;
	InProperty.ExportTextItem_InContainer(Text, Loaded, nullptr, nullptr, PPF_None);
	Loaded->MarkAsGarbage();
	return Text;
}

/** The text of the payload field of InProperty in InComponentLevel, empty when the payload has no such field. */
static FString GetPayloadText(const Record::FComponentLevel& InComponentLevel, const FProperty& InProperty)
{
	const FProperty* Field = InComponentLevel.Payload.GetScriptStruct() != nullptr ? InComponentLevel.Payload.GetScriptStruct()->FindPropertyByName(InProperty.GetFName()) : nullptr;
	FString Text;
	if (Field != nullptr)
	{
		Field->ExportTextItem_InContainer(Text, InComponentLevel.Payload.GetMemory(), nullptr, nullptr, PPF_None);
	}
	return Text;
}

/** The unrecorded saved values InHeader holds, empty when it holds none. */
static TArray<uint32> GetUnrecordedSavedValues(const TOptional<FEntityMetaDataComponentHeader>& InHeader)
{
	const FProperty* Field = InHeader.IsSet() ? FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GetUnrecordedSavedValuesFieldName()) : nullptr;
	return Field != nullptr ? *Field->ContainerPtrToValuePtr<TArray<uint32>>(&InHeader.GetValue()) : TArray<uint32>();
}

/**
 * The classes InComponentLevel's package saves, as its export table names them: the component, saved as InComponentName (of InComponentClass),
 * and the subobject of every header entry, at the entry's subobject name chain under the component, of the entry's class. A level that saves a
 * subobject reference (such as the mesh component's Mesh, saved by a level overridden whole) decodes only with its subobject's class known.
 */
static FEntityMetaDataExportClasses MakeExportClassesOf(const UClass& InComponentClass, FName InComponentName, const Record::FComponentLevel& InComponentLevel)
{
	FEntityMetaDataExportClasses ExportClasses;
	ExportClasses.ClassesByExportKey.Add(FEntityMetaDataExportClasses::MakeExportKey({ InComponentName }), FSoftClassPath(&InComponentClass));
	if (const FEntityMetaDataComponentHeader* Header = InComponentLevel.Header.GetPtrOrNull())
	{
		for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : Header->SubObjects)
		{
			const FSoftClassPath* Class = Header->FindSubObjectClassPath(Pair.Key);
			if (Class == nullptr || Pair.Value.SubObjectNameChain.IsEmpty())
			{
				continue;
			}
			TArray<FName> Names = { InComponentName };
			Names.Append(Pair.Value.SubObjectNameChain);
			ExportClasses.ClassesByExportKey.Add(FEntityMetaDataExportClasses::MakeExportKey(Names), *Class);
		}
	}
	return ExportClasses;
}

/** A property redirect on InClass, built the way FProperty::FindRedirectedPropertyName looks it up. */
static FCoreRedirect MakePropertyRedirect(const UClass& InClass, FName InOldName, FName InNewName)
{
	const FName PackageName = InClass.GetOutermost()->GetFName();
	return FCoreRedirect(ECoreRedirectFlags::Type_Property, FCoreRedirectObjectName(InOldName, InClass.GetFName(), PackageName), FCoreRedirectObjectName(InNewName, InClass.GetFName(), PackageName));
}

/** Registers Redirects for the scope, and brings what follows redirects up to date (RefreshMirroredPropertyRedirects). */
struct FScopedRedirects
{
	TArray<FCoreRedirect> Redirects;

	explicit FScopedRedirects(TArray<FCoreRedirect> InRedirects)
		: Redirects(MoveTemp(InRedirects))
	{
		FCoreRedirects::AddRedirectList(Redirects, TEXT("ManualOnly.EntityMetaData.Parity.RecordRulesChange"));
		RefreshMirroredPropertyRedirects();
	}

	~FScopedRedirects()
	{
		FCoreRedirects::RemoveRedirectList(Redirects, TEXT("ManualOnly.EntityMetaData.Parity.RecordRulesChange"));
		RefreshMirroredPropertyRedirects();
	}
};

/** Makes InClass, which has no registered record rules, have real rules recording only InProperty (null: back to none). */
static void SetRulesForRuleLessClass(const UClass* InClass, const FProperty* InProperty)
{
	UE::EntityMetaData::Tests::GeneratedUtils::SetExtraRecordedPropertyRules(InProperty != nullptr ? InClass : nullptr, InProperty != nullptr ? InProperty->GetFName() : NAME_None);
}

/**
 * A component class loaded now that has no registered record rules and at least one editable bool (the first by path, so runs pick the same
 * one), with its editable bools in OutBools; null when there is none.
 */
static UClass* FindRuleLessComponentClass(TArray<const FBoolProperty*>& OutBools)
{
	TArray<UClass*> Candidates;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		UClass* Class = *It;
		if (!Class->IsChildOf<verse::component>() || Class->HasAnyClassFlags(CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists) || Class->GetOutermost() == GetTransientPackage() || Class->GetName().StartsWith(TEXT("SKEL_")) || Class->GetName().StartsWith(TEXT("REINST_")) || UE::EntityMetaData::Rules::FindComponentRecordRulesClass(*Class) != nullptr)
		{
			continue;
		}
		Candidates.Add(Class);
	}
	Candidates.Sort([](const UClass& A, const UClass& B) { return A.GetPathName() < B.GetPathName(); });
	for (UClass* Class : Candidates)
	{
		OutBools.Reset();
		for (TFieldIterator<FBoolProperty> It(Class); It; ++It)
		{
			if (It->HasAnyPropertyFlags(CPF_Edit) && !It->HasAnyPropertyFlags(CPF_Transient | CPF_SkipSerialization | CPF_Deprecated))
			{
				OutBools.Add(*It);
			}
		}
		if (!OutBools.IsEmpty())
		{
			return Class;
		}
	}
	OutBools.Reset();
	return nullptr;
}

using UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables;

/**
 * A record of one component, added at its level (over its class defaults), with InHeaderBytes and InPayloadBytes, resolved as composing resolves
 * it. InOutTables: the tables every block of bytes of the test is written with, which the record holds.
 */
static bool ResolveAsRecord(const UClass& InClass, const TArray<uint8>& InHeaderBytes, const TArray<uint8>& InPayloadBytes, FTestRecordTables& InOutTables)
{
	const FName ComponentName(TEXT("RecordRulesChangeTest_Mesh"));
	FEntityMetaDataSavedComponentLevelMap Components;
	FEntityMetaDataSavedComponentLevel& Entry = Components.Components.Add(ComponentName);
	Entry.Header = InHeaderBytes;
	Entry.Payload = InPayloadBytes;
	FEntityMetaDataSavedComponentLevelMap Inherited;
	FOverriddenPropertySet MapOverrides;
	FOverriddenPropertyNode& MapRoot = MapOverrides.GetRootOverriddenPropertyNode();
	MapRoot.SetOperation(EOverriddenPropertyOperation::Modified);
	const FMapProperty* MapProperty = CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentLevelMap::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentLevelMap, Components)));
	FOverriddenPropertyNode* MapNode = MapOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, MapRoot, FOverriddenPropertyNodeID(MapProperty));
	MapOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Add, *MapNode, FOverriddenPropertyNodeID::FromMapKey(MapProperty->KeyProp, &ComponentName));
	FEntityMetaDataSavedRecord LevelRecord;
	if (!EncodeStructDelta(*FEntityMetaDataSavedComponentLevelMap::StaticStruct(), &Components, &Inherited, MapOverrides, InOutTables.Tables, LevelRecord.ComponentsDelta.Bytes))
	{
		return false;
	}
	LevelRecord.NameTable = InOutTables.NameTable;
	LevelRecord.AssetPathTable = InOutTables.AssetPathTable;
	// The component's class as its package's export table names it
	LevelRecord.Decoded.ExportClasses.Emplace().ClassesByExportKey.Add(ComponentName.ToString(), FSoftClassPath(&InClass));
	FEntityMetaDataComposedRecord Composed;
	return Compose::ComposeEntityRecordLevel(nullptr, LevelRecord, Composed);
}

/** A component of a record level: its name, its class path, and the bytes the level saved for it (empty: listed without values). */
struct FTestComponent
{
	FName Name;
	FName ClassPath;
	TArray<uint8> Header;
	TArray<uint8> Payload;
};

/**
 * A record level holding InComponents over InInherited (null: the most distant level), resolved as composing resolves it: a component InInherited
 * has is modified, any other added. The result of ComposeEntityRecordLevel: false when some component could not be resolved or holds a value
 * recorded since it was saved. InOutTables: as for ResolveAsRecord. InReplacingInherited: the names the level saved as replacing the inherited
 * component of their name with one of another class (FEntityMetaDataRecordDecoded::ComponentsReplacingInherited).
 */
static bool ResolveTestRecord(const FEntityMetaDataComposedRecord* InInherited, TConstArrayView<FTestComponent> InComponents, FTestRecordTables& InOutTables, FEntityMetaDataComposedRecord& OutComposed, TConstArrayView<FName> InReplacingInherited = {})
{
	FEntityMetaDataSavedComponentLevelMap InheritedMap;
	if (InInherited != nullptr)
	{
		for (const TPair<FName, FEntityMetaDataComposedComponent>& Pair : InInherited->Components)
		{
			InheritedMap.Components.Add(Pair.Key);
		}
	}
	FEntityMetaDataSavedComponentLevelMap Map = InheritedMap;
	FOverriddenPropertySet MapOverrides;
	FOverriddenPropertyNode& MapRoot = MapOverrides.GetRootOverriddenPropertyNode();
	MapRoot.SetOperation(EOverriddenPropertyOperation::Modified);
	const FMapProperty* MapProperty = CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentLevelMap::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentLevelMap, Components)));
	FOverriddenPropertyNode* MapNode = MapOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, MapRoot, FOverriddenPropertyNodeID(MapProperty));
	for (const FTestComponent& Component : InComponents)
	{
		FEntityMetaDataSavedComponentLevel& Entry = Map.Components.Add(Component.Name);
		Entry.Header = Component.Header;
		Entry.Payload = Component.Payload;
		const EOverriddenPropertyOperation Operation = InheritedMap.Components.Contains(Component.Name) ? EOverriddenPropertyOperation::Modified : EOverriddenPropertyOperation::Add;
		MapOverrides.RestoreSubPropertyOperation(Operation, *MapNode, FOverriddenPropertyNodeID::FromMapKey(MapProperty->KeyProp, &Component.Name));
	}
	FEntityMetaDataSavedRecord LevelRecord;
	if (!EncodeStructDelta(*FEntityMetaDataSavedComponentLevelMap::StaticStruct(), &Map, &InheritedMap, MapOverrides, InOutTables.Tables, LevelRecord.ComponentsDelta.Bytes))
	{
		return false;
	}
	LevelRecord.NameTable = InOutTables.NameTable;
	LevelRecord.AssetPathTable = InOutTables.AssetPathTable;
	LevelRecord.Decoded.ComponentsReplacingInherited = TArray<FName>(InReplacingInherited);
	// The components' classes as their package's export table names them
	LevelRecord.Decoded.ExportClasses.Emplace();
	for (const FTestComponent& Component : InComponents)
	{
		LevelRecord.Decoded.ExportClasses->ClassesByExportKey.Add(Component.Name.ToString(), FSoftClassPath(Component.ClassPath.ToString()));
	}
	return Compose::ComposeEntityRecordLevel(InInherited, LevelRecord, OutComposed);
}

/** Replaces the unrecorded saved values InOutHeader holds, as a level saved under other record rules holds them. */
static void SetUnrecordedSavedValues(TArray<uint32> InValues, TOptional<FEntityMetaDataComponentHeader>& InOutHeader)
{
	const FProperty* Field = FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GetUnrecordedSavedValuesFieldName());
	*Field->ContainerPtrToValuePtr<TArray<uint32>>(&InOutHeader.GetValue()) = MoveTemp(InValues);
}

} // namespace UE::EntityMetaData::Tests::RecordRulesChange

/**
 * The record rules recording a property after records were written. A record written before holds no value for it; a level that had
 * overridden it then still has that value in its package, which loading reads. The metadata must not read that level from its record as
 * if it had inherited the value: the record keeps, when written, which values its level saved without recording them, and the entity is
 * flagged stale (ComposeEntityRecordLevel fails, which composing turns into StaleRecord) once the rules record one of them.
 *
 * On BasicShapes_cube, the rules recording one more property while the test asks them to (real rules registered on the cube class, the
 * mesh component's own plus that property). The bool is one the mesh component's rules record (a collision setting), which the test's
 * rules leave out while the test needs it unrecorded:
 * - a level overriding an unrecorded bool keeps it in its unrecorded saved values, and is not stale under the rules it was written with;
 * - the rules then record the bool: loading reads the saved value, the metadata would resolve the default, and the level is stale, as a
 *   component level and as a record;
 * - the opposite change (a property recorded when written, no longer recorded) needs nothing: tagged loading drops the value, the level
 *   is not stale, and a recorded value still holds what loading gives;
 * - a level overridden whole (override root Replace) saves every property: it keeps the unrecorded bool even while the bool holds its
 *   class default, and is stale once the rules record the bool.
 * Renames followed by redirects are not changes of the rules: a value saved without being recorded under a property's old name matches
 * the property under its new name only if the rules record it now, and a recorded value saved under an old name is read into the
 * renamed property, the level not stale.
 * What a record is checked against is computed from the rules at runtime: every source of the mesh visualization mapping (the
 * same-name fields of FEntityMetaDataMeshComponentValues) is part of it, so adding a field to that struct needs nothing more. That exact change needs
 * a rebuild; the rules recording one more mesh property, above, takes the same path from the rules on.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordRulesChangeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.RecordRulesChange", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordRulesChangeTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// Levels captured outside a save: the tests' simulated save says what is saved (a real save of the test's map answers for itself)
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save;
	using namespace UE::EntityMetaData::Tests::RecordRulesChange;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the test, built on its cube mesh component,")))
	{
		return true;
	}
	UClass* MeshClass = LoadObject<UClass>(nullptr, MeshClassPath);
	UTEST_NOT_NULL("The cube mesh component class (VerseEngineAssets)", MeshClass);
	SetExtraRecordedProperty(NAME_None);
	ON_SCOPE_EXIT
	{
		GetLeftOutProperty() = NAME_None;
		SetExtraRecordedProperty(NAME_None);
	};
	// The tables every block of bytes below is written with, as one record's
	FTestRecordTables RecordTables;

	const FBoolProperty* Unrecorded = UE::EntityMetaData::Tests::GeneratedUtils::FindBoolToLeaveUnrecorded(*MeshClass);
	const FBoolProperty* CastShadow = CastField<FBoolProperty>(UE::EntityMetaData::Rules::FindPropertyByVerseName(*MeshClass, TEXT("CastShadow")));
	UTEST_NOT_NULL("The mesh class's editable bool to leave unrecorded", Unrecorded);
	UTEST_NOT_NULL("The mesh class's CastShadow", CastShadow);
	// The mesh component's rules record the bool (its collision settings): the test's rules leave it out until the test has them record it
	if (GetRecordedProperties(*MeshClass).Contains(Unrecorded))
	{
		GetLeftOutProperty() = Unrecorded->GetFName();
		SetExtraRecordedProperty(NAME_None);
	}
	UTEST_FALSE("The mesh class's bool is unrecorded", GetRecordedProperties(*MeshClass).Contains(Unrecorded));
	UTEST_TRUE("The mesh class has an unrecorded editable bool and a recorded CastShadow", GetRecordedProperties(*MeshClass).Contains(CastShadow));
	AddInfo(FString::Printf(TEXT("Unrecorded property: '%s'."), *Unrecorded->GetName()));
	const UObject* Defaults = MeshClass->GetDefaultObject();
	const bool bSavedUnrecorded = !Unrecorded->GetPropertyValue_InContainer(Defaults);
	const bool bSavedCastShadow = !CastShadow->GetPropertyValue_InContainer(Defaults);

	// Nothing to bump by hand when the rules record more: what a record is checked against is computed from the rules as they are, and
	// the mesh component's rules record the sources of the visualization mapping, so a field added to FEntityMetaDataMeshComponentValues
	// (whose same-name component property becomes a source) is part of it with no other change
	{
		const UE::EntityMetaData::Rules::FPayloadMapping* Visualization = UE::EntityMetaData::Rules::FindPayloadMapping(UE::EntityMetaData::Rules::GetMeshVisualizationMappingName());
		UTEST_NOT_NULL("The mesh visualization mapping is registered", Visualization);
		TArray<FName> Sources;
		Visualization->GetSourceProperties(Sources);
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const UE::EntityMetaData::Record::FComponentLevel* CurrentDefaults = UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass);
		const FEntityMetaDataComponentHeader* DefaultHeader = CurrentDefaults != nullptr ? CurrentDefaults->Header.GetPtrOrNull() : nullptr;
		UTEST_TRUE("The mesh class's default header names its subobjects, whose classes are in memory", DefaultHeader != nullptr && DefaultHeader->AreSubObjectClassesInMemory());
		const TArray<const FProperty*> Recorded = GetRecordedProperties(*MeshClass);
		int32 NumSources = 0;
		for (const FName Source : Sources)
		{
			if (const FProperty* Property = UE::EntityMetaData::Rules::FindPropertyByVerseName(*MeshClass, Source))
			{
				++NumSources;
				TestTrue(FString::Printf(TEXT("Visualization source '%s' is among the properties a record is checked against"), *Source.ToString()), Recorded.Contains(Property));
			}
		}
		TestTrue(TEXT("The visualization mapping has sources on the mesh class"), NumSources > 0);
	}

	// The level: the unrecorded bool and CastShadow overridden to the opposite of their defaults
	verse::component* Saved = NewObject<verse::component>(GetTransientPackage(), MeshClass, NAME_None, RF_Transient);
	ON_SCOPE_EXIT
	{
		Saved->MarkAsGarbage();
	};
	Unrecorded->SetPropertyValue_InContainer(Saved, bSavedUnrecorded);
	CastShadow->SetPropertyValue_InContainer(Saved, bSavedCastShadow);
	MarkOverridden(*Unrecorded, *Saved);
	MarkOverridden(*CastShadow, *Saved);
	// Saved is made outside any entity: each of the two reads of its bytes (LoadAsObject) leaves the non-nullable entity reference of the
	// object it reads into without a value, which the engine defaults to a new entity
	AddExpectedMessagePlain(TEXT("Failed to serialize value for non-nullable property"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	const FString LoadingUnrecorded = LoadAsObject(*MeshClass, *Saved, *Unrecorded);
	const FString LoadingCastShadow = LoadAsObject(*MeshClass, *Saved, *CastShadow);

	// Written under the rules that do not record the bool
	UE::EntityMetaData::Record::FComponentLevel Level;
	UTEST_TRUE("The level was captured", UE::EntityMetaData::Write::CaptureComponentLevel(Save.GetContext(), *Saved, Level));
	const uint32 UnrecordedHash = HashPropertyPath(Unrecorded->GetName());
	TestTrue(TEXT("The level keeps the unrecorded bool among its unrecorded saved values"), GetUnrecordedSavedValues(Level.Header).Contains(UnrecordedHash));
	// The defaults levels read until the rules change below, inside a use scope closed before the change (a change waits for the scope)
	TUniquePtr<UE::EntityMetaData::FMetaDataUseScope> WrittenScope = MakeUnique<UE::EntityMetaData::FMetaDataUseScope>();
	const UE::EntityMetaData::Record::FComponentLevel* WrittenDefaults = UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass);
	UTEST_NOT_NULL("The mesh class's defaults level", WrittenDefaults);
	UTEST_TRUE("The mesh class has generated structs", WrittenDefaults->Payload.IsValid());
	UE::EntityMetaData::Record::FComponentLevel Parent;
	Parent.Header = WrittenDefaults->Header;
	Parent.Payload = WrittenDefaults->Payload;
	TArray<uint8> HeaderBytes;
	TArray<uint8> PayloadBytes;
	UTEST_TRUE("The level was saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MeshClass, Parent, Level, RecordTables.Tables, HeaderBytes, PayloadBytes));
	{
		UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
		UTEST_TRUE("Same rules: the level resolves", DecodeComponentLevel(*MeshClass, HeaderBytes, PayloadBytes, *WrittenDefaults, FEntityMetaDataExportClasses(), NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, DecodedLevel));
		TestFalse(TEXT("Same rules: the level is not stale"), HasValuesRecordedSinceSaved(*MeshClass, DecodedLevel.Header.GetPtrOrNull()));
		TestTrue(TEXT("Same rules: the record resolves"), ResolveAsRecord(*MeshClass, HeaderBytes, PayloadBytes, RecordTables));
		TestEqual(TEXT("Same rules: CastShadow holds what loading gives"), GetPayloadText(DecodedLevel, *CastShadow), LoadingCastShadow);
	}

	// The rules record the bool since: the record has no value for it, loading has the saved one
	WrittenScope.Reset();
	SetExtraRecordedProperty(Unrecorded->GetFName());
	{
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const UE::EntityMetaData::Record::FComponentLevel* NewDefaults = UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass);
		UTEST_NOT_NULL("Bool recorded: the mesh class's defaults level", NewDefaults);
		UTEST_TRUE("Bool recorded: the mesh class has generated structs recording it", NewDefaults->Payload.GetScriptStruct() != nullptr && NewDefaults->Payload.GetScriptStruct()->FindPropertyByName(Unrecorded->GetFName()) != nullptr);
		UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
		UTEST_TRUE("Bool recorded: the level resolves", DecodeComponentLevel(*MeshClass, HeaderBytes, PayloadBytes, *NewDefaults, FEntityMetaDataExportClasses(), NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, DecodedLevel));
		AddInfo(FString::Printf(TEXT("Bool recorded since: loading reads '%s', the record alone would give '%s'."), *LoadingUnrecorded, *GetPayloadText(DecodedLevel, *Unrecorded)));
		TestNotEqual(TEXT("Bool recorded: the record alone would not give what loading gives (the case the flag exists for)"), GetPayloadText(DecodedLevel, *Unrecorded), LoadingUnrecorded);
		TestTrue(TEXT("Bool recorded: the level is stale"), HasValuesRecordedSinceSaved(*MeshClass, DecodedLevel.Header.GetPtrOrNull()));
		TestFalse(TEXT("Bool recorded: the record is stale (does not resolve)"), ResolveAsRecord(*MeshClass, HeaderBytes, PayloadBytes, RecordTables));
	}

	// The opposite: written while the rules record the bool, read once they no longer do
	UE::EntityMetaData::Record::FComponentLevel RecordedLevel;
	UTEST_TRUE("Written with the bool recorded: the level was captured", UE::EntityMetaData::Write::CaptureComponentLevel(Save.GetContext(), *Saved, RecordedLevel));
	TestFalse(TEXT("Written with the bool recorded: the bool is not among the unrecorded saved values"), GetUnrecordedSavedValues(RecordedLevel.Header).Contains(UnrecordedHash));
	TUniquePtr<UE::EntityMetaData::FMetaDataUseScope> RecordingScope = MakeUnique<UE::EntityMetaData::FMetaDataUseScope>();
	const UE::EntityMetaData::Record::FComponentLevel* RecordingDefaults = UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass);
	UTEST_NOT_NULL("Written with the bool recorded: the mesh class has generated structs", RecordingDefaults);
	UE::EntityMetaData::Record::FComponentLevel RecordingParent;
	RecordingParent.Header = RecordingDefaults->Header;
	RecordingParent.Payload = RecordingDefaults->Payload;
	TArray<uint8> RecordedHeaderBytes;
	TArray<uint8> RecordedPayloadBytes;
	UTEST_TRUE("Written with the bool recorded: the level was saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MeshClass, RecordingParent, RecordedLevel, RecordTables.Tables, RecordedHeaderBytes, RecordedPayloadBytes));
	RecordingScope.Reset();
	SetExtraRecordedProperty(NAME_None);
	{
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const UE::EntityMetaData::Record::FComponentLevel* CurrentDefaults = UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass);
		UTEST_NOT_NULL("Bool no longer recorded: the mesh class has generated structs", CurrentDefaults);
		UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
		UTEST_TRUE("Bool no longer recorded: the level resolves", DecodeComponentLevel(*MeshClass, RecordedHeaderBytes, RecordedPayloadBytes, *CurrentDefaults, FEntityMetaDataExportClasses(), NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, DecodedLevel));
		TestFalse(TEXT("Bool no longer recorded: the level is not stale"), HasValuesRecordedSinceSaved(*MeshClass, DecodedLevel.Header.GetPtrOrNull()));
		TestTrue(TEXT("Bool no longer recorded: the record resolves"), ResolveAsRecord(*MeshClass, RecordedHeaderBytes, RecordedPayloadBytes, RecordTables));
		TestEqual(TEXT("Bool no longer recorded: CastShadow holds what loading gives"), GetPayloadText(DecodedLevel, *CastShadow), LoadingCastShadow);
	}

	// A rename followed by a redirect is not a change of the rules: tagged loading reads the old name into the renamed property, as
	// loading does. A value saved without being recorded under the property's old name (a level saved before the rename): with the
	// bool still not recorded the level is not stale; recorded since under its new name, it is (its previous name is matched)
	{
		UE::EntityMetaData::Record::FComponentLevel OldNameLevel;
		UTEST_TRUE("Old name: the level was captured", UE::EntityMetaData::Write::CaptureComponentLevel(Save.GetContext(), *Saved, OldNameLevel));
		const FName OldName(TEXT("RecordRulesChangeTest_OldName"));
		const FProperty* OldNameField = FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GetUnrecordedSavedValuesFieldName());
		*OldNameField->ContainerPtrToValuePtr<TArray<uint32>>(&OldNameLevel.Header.GetValue()) = { HashPropertyPath(OldName.ToString()) };
		TUniquePtr<UE::EntityMetaData::FMetaDataUseScope> OldScope = MakeUnique<UE::EntityMetaData::FMetaDataUseScope>();
		const UE::EntityMetaData::Record::FComponentLevel* OldDefaults = UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass);
		UTEST_NOT_NULL("Old name: the mesh class has generated structs", OldDefaults);
		UE::EntityMetaData::Record::FComponentLevel OldParent;
		OldParent.Header = OldDefaults->Header;
		OldParent.Payload = OldDefaults->Payload;
		TArray<uint8> OldHeaderBytes;
		TArray<uint8> OldPayloadBytes;
		UTEST_TRUE("Old name: the level was saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MeshClass, OldParent, OldNameLevel, RecordTables.Tables, OldHeaderBytes, OldPayloadBytes));

		OldScope.Reset();
		FScopedRedirects Rename({ MakePropertyRedirect(*Unrecorded->GetOwnerClass(), OldName, Unrecorded->GetFName()) });
		{
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
			UTEST_TRUE("Renamed, still not recorded: the level resolves", DecodeComponentLevel(*MeshClass, OldHeaderBytes, OldPayloadBytes, *UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass), FEntityMetaDataExportClasses(), NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, DecodedLevel));
			TestFalse(TEXT("Renamed, still not recorded: the level is not stale"), HasValuesRecordedSinceSaved(*MeshClass, DecodedLevel.Header.GetPtrOrNull()));
		}
		SetExtraRecordedProperty(Unrecorded->GetFName());
		{
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
			UTEST_TRUE("Renamed and recorded since: the level resolves", DecodeComponentLevel(*MeshClass, OldHeaderBytes, OldPayloadBytes, *UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass), FEntityMetaDataExportClasses(), NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, DecodedLevel));
			TestTrue(TEXT("Renamed and recorded since: the level is stale (matched by its previous name)"), HasValuesRecordedSinceSaved(*MeshClass, DecodedLevel.Header.GetPtrOrNull()));
		}
		SetExtraRecordedProperty(NAME_None);
	}

	// A recorded property renamed with a redirect: its value, saved under the old name, is read into the renamed property (mirrored
	// redirects) and the level is not stale; the record resolves to what loading gives. Written by a copy of the generated payload struct
	// with CastShadow's field under the old name, as a level saved before the rename wrote it.
	{
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const UE::EntityMetaData::Record::FComponentLevel* PayloadDefaults = UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass);
		UTEST_NOT_NULL("Recorded rename: the mesh class has generated structs", PayloadDefaults);
		const UScriptStruct* PayloadStruct = PayloadDefaults->Payload.GetScriptStruct();
		const FName OldCastShadow(TEXT("RecordRulesChangeTest_OldCastShadow"));
		const UScriptStruct* OldType = MakeGeneratedStruct(TEXT("RecordRulesChangeTest_OldPayload"), [PayloadStruct, CastShadow, OldCastShadow](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
		{
			for (TFieldIterator<FProperty> It(PayloadStruct); It; ++It)
			{
				OutFields.Add(CastFieldChecked<FProperty>(FField::Duplicate(*It, &InOwner, It->GetFName() == CastShadow->GetFName() ? OldCastShadow : It->GetFName())));
			}
		});
		FInstancedStruct OldValue(OldType);
		FInstancedStruct OldDefaultsValue(OldType);
		const FBoolProperty* OldField = CastFieldChecked<FBoolProperty>(OldType->FindPropertyByName(OldCastShadow));
		OldField->SetPropertyValue_InContainer(OldDefaultsValue.GetMutableMemory(), !bSavedCastShadow);
		OldField->SetPropertyValue_InContainer(OldValue.GetMutableMemory(), bSavedCastShadow);
		FOverriddenPropertySet OldOverrides;
		FOverriddenPropertyNode& OldRoot = OldOverrides.GetRootOverriddenPropertyNode();
		OldRoot.SetOperation(EOverriddenPropertyOperation::Modified);
		OldOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, OldRoot, FOverriddenPropertyNodeID(OldField));
		TArray<uint8> OldPayloadBytes;
		UTEST_TRUE("Recorded rename: the level holding the old name was written", EncodeStructDelta(*OldType, OldValue.GetMutableMemory(), OldDefaultsValue.GetMemory(), OldOverrides, RecordTables.Tables, OldPayloadBytes));
		FEntityMetaDataComponentHeader HeaderValue = PayloadDefaults->Header.GetValue();
		FOverriddenPropertySet NoOverrides;
		TArray<uint8> HeaderBytesNoChange;
		UTEST_TRUE("Recorded rename: the level's header was written", EncodeStructDelta(*FEntityMetaDataSavedComponentHeader::StaticStruct(), &HeaderValue, PayloadDefaults->Header.GetPtrOrNull(), NoOverrides, RecordTables.Tables, HeaderBytesNoChange));

		FScopedRedirects Rename({ MakePropertyRedirect(*CastShadow->GetOwnerClass(), OldCastShadow, CastShadow->GetFName()) });
		UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
		UTEST_TRUE("Recorded rename: the level resolves", DecodeComponentLevel(*MeshClass, HeaderBytesNoChange, OldPayloadBytes, *UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass), FEntityMetaDataExportClasses(), NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, DecodedLevel));
		TestFalse(TEXT("Recorded rename: the level is not stale"), HasValuesRecordedSinceSaved(*MeshClass, DecodedLevel.Header.GetPtrOrNull()));
		TestEqual(TEXT("Recorded rename: CastShadow holds the value saved under the old name, as loading reads it"), GetPayloadText(DecodedLevel, *CastShadow), LoadingCastShadow);
		TestTrue(TEXT("Recorded rename: the record resolves"), ResolveAsRecord(*MeshClass, HeaderBytesNoChange, OldPayloadBytes, RecordTables));
	}
	// Read results (UE::EntityMetaData::Read::FReadResult) over records composed as composing composes them. A prefab level saved
	// while CastShadow was not recorded, recorded since (written as that level wrote it: CastShadow left out of its payload, kept among its
	// unrecorded saved values): the record lists CastShadow among the stale fields of its mesh component, and the mesh visualization, which
	// reads CastShadow, is Stale and names CastShadow. An instance level over that prefab level that sets CastShadow again reads Valid; an
	// instance level that sets nothing is still Stale. A stale value the visualization does not read leaves the visualization Valid. A
	// component whose class is not in memory makes the visualization Stale, and Unavailable (its output untouched) when the record has no
	// mesh component, as the component of unknown class may be the mesh component.
	{
		using namespace UE::EntityMetaData;
		const FName MeshName(TEXT("RecordRulesChangeTest_Mesh"));
		const FName MeshClassName(*MeshClass->GetPathName());
		const FName CastShadowPath = CastShadow->GetFName();
		UTEST_TRUE("Read results: CastShadow is a field the mesh visualization reads", UE::EntityMetaData::Read::IsMeshVisualizationField(CastShadowPath));
		UTEST_FALSE("Read results: the unrecorded bool is not one the mesh visualization reads", UE::EntityMetaData::Read::IsMeshVisualizationField(Unrecorded->GetFName()));
		Record::FComponentLevel DefaultsParent;
		{
			const FMetaDataUseScope UseScope;
			const Record::FComponentLevel* ReadDefaults = Record::GetDefaultsLevel(*MeshClass);
			UTEST_NOT_NULL("Read results: the mesh class has generated structs", ReadDefaults);
			DefaultsParent.Header = ReadDefaults->Header;
			DefaultsParent.Payload = ReadDefaults->Payload;
		}

		verse::component* Plain = NewObject<verse::component>(GetTransientPackage(), MeshClass, NAME_None, RF_Transient);
		verse::component* Setting = NewObject<verse::component>(GetTransientPackage(), MeshClass, NAME_None, RF_Transient);
		verse::component* PrefabSource = NewObject<verse::component>(GetTransientPackage(), MeshClass, NAME_None, RF_Transient);
		ON_SCOPE_EXIT
		{
			Plain->MarkAsGarbage();
			Setting->MarkAsGarbage();
			PrefabSource->MarkAsGarbage();
		};
		Unrecorded->SetPropertyValue_InContainer(PrefabSource, bSavedUnrecorded);
		MarkOverridden(*Unrecorded, *PrefabSource);
		CastShadow->SetPropertyValue_InContainer(Setting, bSavedCastShadow);
		MarkOverridden(*CastShadow, *Setting);

		// The prefab level: an edit of the unrecorded bool, whose unrecorded saved values are made to name CastShadow instead
		Record::FComponentLevel PrefabLevel;
		UTEST_TRUE("Read results: the prefab level was captured", Write::CaptureComponentLevel(Save.GetContext(), *PrefabSource, PrefabLevel));
		SetUnrecordedSavedValues({ HashPropertyPath(CastShadow->GetName()) }, PrefabLevel.Header);
		FTestComponent Prefab
		{
			.Name = MeshName,
			.ClassPath = MeshClassName,
		};
		UTEST_TRUE("Read results: the prefab level was saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MeshClass, DefaultsParent, PrefabLevel, RecordTables.Tables, Prefab.Header, Prefab.Payload));
		FEntityMetaDataComposedRecord PrefabRecord;
		TestFalse(TEXT("Read results, prefab level: the record is stale (does not resolve)"), ResolveTestRecord(nullptr, { Prefab }, RecordTables, PrefabRecord));
		const FEntityMetaDataComposedComponent* PrefabMesh = PrefabRecord.Components.Find(MeshName);
		UTEST_NOT_NULL("Read results, prefab level: the mesh component resolves", PrefabMesh);
		TestTrue(TEXT("Read results, prefab level: CastShadow is among the mesh component's stale fields"), PrefabMesh->StaleFields.Contains(CastShadowPath));
		{
			FEntityMetaDataMeshComponentValues Visualization;
			const Read::FReadResult Read = Read::Private::ReadComponentValues(PrefabRecord, EIssue::StaleRecord, Visualization);
			TestTrue(TEXT("Read results, prefab level: the visualization is Stale"), Read.Status == Read::EReadStatus::Stale);
			TestTrue(TEXT("Read results, prefab level: its stale fields name CastShadow"), Read.StaleFields.Contains(CastShadowPath));
			TestTrue(TEXT("Read results, prefab level: its CastShadow is not the one the level saved, which loading reads (stale indeed)"), Read.HasOutput() && bool(Visualization.CastShadow) != bSavedCastShadow);
		}

		// An instance level setting CastShadow again, and one setting nothing
		Record::FComponentLevel InstanceParent;
		InstanceParent.Header = PrefabMesh->Header;
		InstanceParent.Payload = PrefabMesh->Payload;
		Record::FComponentLevel InstanceLevel;
		UTEST_TRUE("Read results: the instance level was captured", Write::CaptureComponentLevel(Save.GetContext(), *Setting, InstanceLevel));
		FTestComponent Instance
		{
			.Name = MeshName,
			.ClassPath = MeshClassName,
		};
		UTEST_TRUE("Read results: the instance level was saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MeshClass, InstanceParent, InstanceLevel, RecordTables.Tables, Instance.Header, Instance.Payload));
		{
			FEntityMetaDataComposedRecord InstanceRecord;
			TestTrue(TEXT("Read results, instance setting CastShadow: its own level resolves"), ResolveTestRecord(&PrefabRecord, { Instance }, RecordTables, InstanceRecord));
			const FEntityMetaDataComposedComponent* InstanceMesh = InstanceRecord.Components.Find(MeshName);
			UTEST_NOT_NULL("Read results, instance setting CastShadow: the mesh component resolves", InstanceMesh);
			TestFalse(TEXT("Read results, instance setting CastShadow: CastShadow is no longer a stale field"), InstanceMesh->StaleFields.Contains(CastShadowPath));
			FEntityMetaDataMeshComponentValues Visualization;
			const Read::FReadResult Read = Read::Private::ReadComponentValues(InstanceRecord, EIssue::InheritsStaleRecord, Visualization);
			TestTrue(TEXT("Read results, instance setting CastShadow: the visualization is Valid"), Read.Status == Read::EReadStatus::Valid && !Read.HasStaleEntries());
			TestTrue(TEXT("Read results, instance setting CastShadow: its CastShadow is the one the instance set"), Read.HasOutput() && bool(Visualization.CastShadow) == bSavedCastShadow);
		}
		{
			FEntityMetaDataComposedRecord UnsetRecord;
			const FTestComponent UnsetMesh
			{
				.Name = MeshName,
				.ClassPath = MeshClassName,
			};
			TestTrue(TEXT("Read results, instance setting nothing: its own level resolves"), ResolveTestRecord(&PrefabRecord, { UnsetMesh }, RecordTables, UnsetRecord));
			FEntityMetaDataMeshComponentValues Visualization;
			const Read::FReadResult Read = Read::Private::ReadComponentValues(UnsetRecord, EIssue::InheritsStaleRecord, Visualization);
			TestTrue(TEXT("Read results, instance setting nothing: the visualization is Stale, naming CastShadow (passed down)"), Read.Status == Read::EReadStatus::Stale && Read.StaleFields.Contains(CastShadowPath));
		}

		// A component whose class is not in memory, in a package that exists (so loading does not drop it as gone)
		const TCHAR* const ExistingPackage = TEXT("/Engine/BasicShapes/Cube");
		UTEST_TRUE("Read results: the package of the unknown class exists", FPackageName::DoesPackageExist(ExistingPackage));
		const FTestComponent Unknown
		{
			.Name = FName(TEXT("RecordRulesChangeTest_Unknown")),
			.ClassPath = FName(*FString::Printf(TEXT("%s.RecordRulesChangeTest_NoSuchClass"), ExistingPackage)),
		};
		AddExpectedMessagePlain(TEXT("which is not in memory; it is left out"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
		FTestComponent PlainMesh
		{
			.Name = MeshName,
			.ClassPath = MeshClassName,
		};
		Record::FComponentLevel PlainLevel;
		UTEST_TRUE("Read results: the plain level was captured and saved", Write::CaptureComponentLevel(Save.GetContext(), *Plain, PlainLevel) && UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MeshClass, DefaultsParent, PlainLevel, RecordTables.Tables, PlainMesh.Header, PlainMesh.Payload));
		{
			FEntityMetaDataComposedRecord PlainRecord;
			TestTrue(TEXT("Read results, mesh alone: the record resolves"), ResolveTestRecord(nullptr, { PlainMesh }, RecordTables, PlainRecord));
			FEntityMetaDataMeshComponentValues Visualization;
			TestTrue(TEXT("Read results, mesh alone: the visualization is Valid"), Read::Private::ReadComponentValues(PlainRecord, EIssue::None, Visualization).Status == Read::EReadStatus::Valid);
		}
		{
			FEntityMetaDataComposedRecord WithUnknown;
			TestFalse(TEXT("Read results, mesh and unknown: the record is stale (does not resolve)"), ResolveTestRecord(nullptr, { PlainMesh, Unknown }, RecordTables, WithUnknown));
			TestTrue(TEXT("Read results, mesh and unknown: the record names the unresolved component"), WithUnknown.UncomposedComponents.ContainsByPredicate([&Unknown](const FEntityMetaDataUncomposedComponent& Entry) { return Entry.Name == Unknown.Name && Entry.ClassPath == FTopLevelAssetPath(Unknown.ClassPath.ToString()); }));
			FEntityMetaDataMeshComponentValues Visualization;
			const Read::FReadResult Read = Read::Private::ReadComponentValues(WithUnknown, EIssue::StaleRecord, Visualization);
			TestTrue(TEXT("Read results, mesh and unknown: the visualization is Stale, naming the unknown component"), Read.Status == Read::EReadStatus::Stale && Read.UnresolvedComponents.Contains(Unknown.Name));
		}
		{
			FEntityMetaDataComposedRecord UnknownOnly;
			TestFalse(TEXT("Read results, unknown alone: the record is stale (does not resolve)"), ResolveTestRecord(nullptr, { Unknown }, RecordTables, UnknownOnly));
			FEntityMetaDataMeshComponentValues Visualization;
			Visualization.TranslucencySortPriority = 4321;
			const Read::FReadResult Read = Read::Private::ReadComponentValues(UnknownOnly, EIssue::StaleRecord, Visualization);
			TestTrue(TEXT("Read results, unknown alone: the visualization is Unavailable"), Read.Status == Read::EReadStatus::Unavailable && !Read.HasOutput());
			TestEqual(TEXT("Read results, unknown alone: the output is untouched"), Visualization.TranslucencySortPriority, int64(4321));
			FEntityMetaDataComposedRecord Empty;
			TestTrue(TEXT("Read results, no component at all: the visualization is NotPresent"), Read::Private::ReadComponentValues(Empty, EIssue::None, Visualization).Status == Read::EReadStatus::NotPresent);
		}

		// A stale value the visualization does not read: the unrecorded bool, recorded since the level holding it was saved
		SetExtraRecordedProperty(Unrecorded->GetFName());
		{
			FEntityMetaDataComposedRecord UnrelatedRecord;
			const FTestComponent UnrelatedMeshLevel
			{
				.Name = MeshName,
				.ClassPath = MeshClassName,
				.Header = HeaderBytes,
				.Payload = PayloadBytes,
			};
			TestFalse(TEXT("Read results, unrelated stale value: the record is stale (does not resolve)"), ResolveTestRecord(nullptr, { UnrelatedMeshLevel }, RecordTables, UnrelatedRecord));
			const FEntityMetaDataComposedComponent* UnrelatedMesh = UnrelatedRecord.Components.Find(MeshName);
			TestTrue(TEXT("Read results, unrelated stale value: the bool is among the mesh component's stale fields"), UnrelatedMesh != nullptr && UnrelatedMesh->StaleFields.Contains(Unrecorded->GetFName()));
			FEntityMetaDataMeshComponentValues Visualization;
			const Read::FReadResult Read = Read::Private::ReadComponentValues(UnrelatedRecord, EIssue::StaleRecord, Visualization);
			TestTrue(TEXT("Read results, unrelated stale value: the visualization is Valid"), Read.Status == Read::EReadStatus::Valid && !Read.HasStaleEntries());
		}
		SetExtraRecordedProperty(NAME_None);
	}

	// A level overridden whole (override root Replace, as content saved overridden whole restores it) saves every property, the unrecorded
	// bool too while it holds its class default: loading keeps that saved value over a later class default change, so the level keeps the
	// bool among its unrecorded saved values and is stale once the rules record it
	{
		verse::component* Whole = NewObject<verse::component>(GetTransientPackage(), MeshClass, NAME_None, RF_Transient);
		ON_SCOPE_EXIT
		{
			Whole->MarkAsGarbage();
		};
		FOverridableManager::Get().RestoreOverrideOperation(Whole, EOverriddenPropertyOperation::Replace, /*bNeedsSubobjectTemplateInstantiation*/ false);
		const FOverriddenPropertySet* WholeOverrides = FOverridableManager::Get().GetOverriddenProperties(Whole);
		UTEST_TRUE("Overridden whole: the component's override root is Replace", WholeOverrides != nullptr && WholeOverrides->GetRootOverriddenPropertyNode().GetOperation() == EOverriddenPropertyOperation::Replace);
		UTEST_TRUE("Overridden whole: the unrecorded bool holds its class default", Unrecorded->Identical_InContainer(Whole, Defaults));
		UE::EntityMetaData::Record::FComponentLevel WholeLevel;
		UTEST_TRUE("Overridden whole: the level was captured", UE::EntityMetaData::Write::CaptureComponentLevel(Save.GetContext(), *Whole, WholeLevel));
		TestTrue(TEXT("Overridden whole: the bool, saved with its class default value, is among the unrecorded saved values"), GetUnrecordedSavedValues(WholeLevel.Header).Contains(UnrecordedHash));
		TArray<uint8> WholeHeaderBytes;
		TArray<uint8> WholePayloadBytes;
		{
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			const UE::EntityMetaData::Record::FComponentLevel* CurrentDefaults = UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass);
			UTEST_NOT_NULL("Overridden whole: the mesh class has generated structs", CurrentDefaults);
			UE::EntityMetaData::Record::FComponentLevel WholeParent;
			WholeParent.Header = CurrentDefaults->Header;
			WholeParent.Payload = CurrentDefaults->Payload;
			UTEST_TRUE("Overridden whole: the level was saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MeshClass, WholeParent, WholeLevel, RecordTables.Tables, WholeHeaderBytes, WholePayloadBytes));
		}
		SetExtraRecordedProperty(Unrecorded->GetFName());
		{
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			const UE::EntityMetaData::Record::FComponentLevel* NewDefaults = UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass);
			UTEST_NOT_NULL("Overridden whole, bool recorded: the mesh class has generated structs", NewDefaults);
			UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
			// The level saves every property, the Mesh subobject reference too: its package exports that subobject
			const FEntityMetaDataExportClasses WholeExportClasses = MakeExportClassesOf(*MeshClass, NAME_None, WholeLevel);
			FString DecodeError;
			const bool bWholeDecoded = DecodeComponentLevel(*MeshClass, WholeHeaderBytes, WholePayloadBytes, *NewDefaults, WholeExportClasses, NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, DecodedLevel, &DecodeError);
			if (!bWholeDecoded)
			{
				AddError(FString::Printf(TEXT("Overridden whole, bool recorded: the level does not resolve: %s"), *DecodeError));
			}
			else
			{
				TestTrue(TEXT("Overridden whole, bool recorded: the level is stale"), HasValuesRecordedSinceSaved(*MeshClass, DecodedLevel.Header.GetPtrOrNull()));
			}
		}
		SetExtraRecordedProperty(NAME_None);
	}

	// A component class without record rules: its components' edits are kept as one marker value, not one per edited property (such a
	// class records nothing, so every edit would be listed). Once the class has rules, a level saved with edits is stale; a level saved
	// without any is not.
	{
		TArray<const FBoolProperty*> Bools;
		UClass* RuleLess = FindRuleLessComponentClass(Bools);
		UTEST_NOT_NULL("A loaded component class without record rules and with an editable bool (the engine's own component classes hold several)", RuleLess);
		ON_SCOPE_EXIT
		{
			SetRulesForRuleLessClass(nullptr, nullptr);
		};
		AddInfo(FString::Printf(TEXT("Component class without record rules: '%s' (%d editable bools)."), *RuleLess->GetPathName(), Bools.Num()));
		const UObject* RuleLessDefaults = RuleLess->GetDefaultObject();

		verse::component* Edited = NewObject<verse::component>(GetTransientPackage(), RuleLess, NAME_None, RF_Transient);
		verse::component* Unedited = NewObject<verse::component>(GetTransientPackage(), RuleLess, NAME_None, RF_Transient);
		ON_SCOPE_EXIT
		{
			Edited->MarkAsGarbage();
			Unedited->MarkAsGarbage();
		};
		for (const FBoolProperty* Bool : Bools)
		{
			Bool->SetPropertyValue_InContainer(Edited, !Bool->GetPropertyValue_InContainer(RuleLessDefaults));
			MarkOverridden(*Bool, *Edited);
		}

		UE::EntityMetaData::Record::FComponentLevel EditedLevel;
		UE::EntityMetaData::Record::FComponentLevel UneditedLevel;
		UTEST_TRUE("Rule-less: both levels were captured", UE::EntityMetaData::Write::CaptureComponentLevel(Save.GetContext(), *Edited, EditedLevel) && UE::EntityMetaData::Write::CaptureComponentLevel(Save.GetContext(), *Unedited, UneditedLevel));
		const TArray<uint32> EditedValues = GetUnrecordedSavedValues(EditedLevel.Header);
		TestEqual(TEXT("Rule-less, edited: one value whatever the number of edits (no hash per property)"), EditedValues.Num(), 1);
		TestTrue(TEXT("Rule-less, edited: that value is the no-record-rules marker"), EditedValues.Contains(GetNoRecordRulesMarker()));
		TestTrue(TEXT("Rule-less, not edited: nothing is kept"), GetUnrecordedSavedValues(UneditedLevel.Header).IsEmpty());

		TUniquePtr<UE::EntityMetaData::FMetaDataUseScope> RuleLessScope = MakeUnique<UE::EntityMetaData::FMetaDataUseScope>();
		const UE::EntityMetaData::Record::FComponentLevel* RuleLessDefaultsLevel = UE::EntityMetaData::Record::GetDefaultsLevel(*RuleLess);
		UTEST_NOT_NULL("Rule-less: the class's defaults level", RuleLessDefaultsLevel);
		UTEST_TRUE("Rule-less: the class has generated structs", RuleLessDefaultsLevel->Payload.IsValid());
		UE::EntityMetaData::Record::FComponentLevel RuleLessParent;
		RuleLessParent.Header = RuleLessDefaultsLevel->Header;
		RuleLessParent.Payload = RuleLessDefaultsLevel->Payload;
		TArray<uint8> EditedHeaderBytes;
		TArray<uint8> EditedPayloadBytes;
		TArray<uint8> UneditedHeaderBytes;
		TArray<uint8> UneditedPayloadBytes;
		UTEST_TRUE("Rule-less: both levels were saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*RuleLess, RuleLessParent, EditedLevel, RecordTables.Tables, EditedHeaderBytes, EditedPayloadBytes) && UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*RuleLess, RuleLessParent, UneditedLevel, RecordTables.Tables, UneditedHeaderBytes, UneditedPayloadBytes));
		AddInfo(FString::Printf(TEXT("Rule-less header bytes: edited %d, not edited %d (%d edits)."), EditedHeaderBytes.Num(), UneditedHeaderBytes.Num(), Bools.Num()));
		{
			UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
			UTEST_TRUE("Rule-less, no rules yet: the edited level resolves", DecodeComponentLevel(*RuleLess, EditedHeaderBytes, EditedPayloadBytes, *RuleLessDefaultsLevel, FEntityMetaDataExportClasses(), NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, DecodedLevel));
			TestFalse(TEXT("Rule-less, no rules yet: the edited level is not stale"), HasValuesRecordedSinceSaved(*RuleLess, DecodedLevel.Header.GetPtrOrNull()));
		}

		// The class has rules since, recording one of the edited bools
		RuleLessScope.Reset();
		SetRulesForRuleLessClass(RuleLess, Bools[0]);
		const UE::EntityMetaData::FMetaDataUseScope RulesScope;
		const UE::EntityMetaData::Record::FComponentLevel* RulesDefaultsLevel = UE::EntityMetaData::Record::GetDefaultsLevel(*RuleLess);
		UTEST_NOT_NULL("Rules since: the class's defaults level", RulesDefaultsLevel);
		UTEST_TRUE("Rules since: the class has generated structs recording the bool", RulesDefaultsLevel->Payload.GetScriptStruct() != nullptr && RulesDefaultsLevel->Payload.GetScriptStruct()->FindPropertyByName(Bools[0]->GetFName()) != nullptr);
		{
			UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
			UTEST_TRUE("Rules since: the edited level resolves", DecodeComponentLevel(*RuleLess, EditedHeaderBytes, EditedPayloadBytes, *RulesDefaultsLevel, FEntityMetaDataExportClasses(), NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, DecodedLevel));
			TestTrue(TEXT("Rules since: the edited level is stale"), HasValuesRecordedSinceSaved(*RuleLess, DecodedLevel.Header.GetPtrOrNull()));
			TestFalse(TEXT("Rules since: the edited record is stale (does not resolve)"), ResolveAsRecord(*RuleLess, EditedHeaderBytes, EditedPayloadBytes, RecordTables));
		}
		{
			UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
			UTEST_TRUE("Rules since: the level saved without edits resolves", DecodeComponentLevel(*RuleLess, UneditedHeaderBytes, UneditedPayloadBytes, *RulesDefaultsLevel, FEntityMetaDataExportClasses(), NAME_None, UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, DecodedLevel));
			TestFalse(TEXT("Rules since: the level saved without edits is not stale"), HasValuesRecordedSinceSaved(*RuleLess, DecodedLevel.Header.GetPtrOrNull()));
			TestTrue(TEXT("Rules since: the record saved without edits resolves"), ResolveAsRecord(*RuleLess, UneditedHeaderBytes, UneditedPayloadBytes, RecordTables));
		}
	}
	return true;
}

/**
 * Compose never reads a level's values over class defaults in place of parent values it does not have.
 *
 * Inherited without values: a prefab level whose mesh component compose could not compose holds it without values (no header) and lists it
 * uncomposed. An instance level setting the mesh's CastShadow over it, or listing the mesh without values, composes false: the mesh component
 * stays as inherited, without values and uncomposed, and the mesh reader is not Valid (loading reads the instance over the prefab's values,
 * which the record does not have; read over class defaults, the mesh would answer the class's values as Valid).
 *
 * Inherited with a parent level's values, in a record built by hand: a chain of three levels, a base prefab level with the mesh's values (here
 * the class defaults), a derived prefab level whose composed record the test builds with the mesh holding the base's values and listed
 * uncomposed, and an instance level. Compose itself never gives this state (a component it could not compose holds no values), but a hand-built
 * record may. The instance setting CastShadow, or listing the mesh without values, composes false and the mesh stays uncomposed: read over the
 * base's values, the mesh would answer them as Valid, where loading reads the derived level's.
 *
 * Inherited uncomposed and absent from the inherited components: a parent level that added the mesh itself and could not compose it lists it
 * uncomposed with no component (with no class when its package has no export of that name). An instance level adding the mesh composes false
 * and the mesh stays uncomposed (loading folds it onto the parent's mesh, KEB_ArchetypeByClassAndName), unless the instance level saved the
 * mesh as replacing the inherited one (ComponentsReplacingInherited) and the parent's entry names another class, known: loading then creates
 * the mesh from its class defaults, and compose is true. Listed as replacing over an entry with no class, or with the mesh's own class, the
 * mesh stays unknown: the list was written against the class the parent level had then. A parent level whose components could not be read at
 * all (FEntityMetaDataComposedRecord::bComponentListUnknown) keeps an added mesh unknown the same way, and the flag carries down.
 *
 * The same level composes over class defaults.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposeWithoutParentValuesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Compose.WithoutParentValues", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposeWithoutParentValuesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// Levels captured outside a save: the tests' simulated save says what is saved
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save;
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::RecordRulesChange;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the test, built on its cube mesh component,")))
	{
		return true;
	}
	UClass* MeshClass = LoadObject<UClass>(nullptr, MeshClassPath);
	UTEST_NOT_NULL("The cube mesh component class (VerseEngineAssets)", MeshClass);
	FTestRecordTables RecordTables;
	const FName MeshName(TEXT("ComposeWithoutParentValuesTest_Mesh"));
	const FName MeshClassName(*MeshClass->GetPathName());
	auto IsUncomposed = [MeshName](const FEntityMetaDataComposedRecord& InRecord)
	{
		return InRecord.UncomposedComponents.ContainsByPredicate([MeshName](const FEntityMetaDataUncomposedComponent& Entry) { return Entry.Name == MeshName; });
	};

	// The level: the mesh's CastShadow set to the opposite of its default, saved over the class defaults
	FTestComponent SetsCastShadow
	{
		.Name = MeshName,
		.ClassPath = MeshClassName,
	};
	{
		const FBoolProperty* CastShadow = CastField<FBoolProperty>(UE::EntityMetaData::Rules::FindPropertyByVerseName(*MeshClass, TEXT("CastShadow")));
		UTEST_NOT_NULL("The mesh class's CastShadow", CastShadow);
		const FMetaDataUseScope UseScope;
		const Record::FComponentLevel* Defaults = Record::GetDefaultsLevel(*MeshClass);
		UTEST_NOT_NULL("The mesh class has generated structs", Defaults);
		Record::FComponentLevel DefaultsParent;
		DefaultsParent.Header = Defaults->Header;
		DefaultsParent.Payload = Defaults->Payload;
		verse::component* Setting = NewObject<verse::component>(GetTransientPackage(), MeshClass, NAME_None, RF_Transient);
		ON_SCOPE_EXIT
		{
			Setting->MarkAsGarbage();
		};
		CastShadow->SetPropertyValue_InContainer(Setting, !CastShadow->GetPropertyValue_InContainer(MeshClass->GetDefaultObject()));
		MarkOverridden(*CastShadow, *Setting);
		Record::FComponentLevel Level;
		UTEST_TRUE("The level setting CastShadow was captured", Write::CaptureComponentLevel(Save.GetContext(), *Setting, Level));
		UTEST_TRUE("The level setting CastShadow was saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MeshClass, DefaultsParent, Level, RecordTables.Tables, SetsCastShadow.Header, SetsCastShadow.Payload));
		FEntityMetaDataComposedRecord Composed;
		TestTrue(TEXT("Over class defaults: the level composes"), ResolveTestRecord(nullptr, { SetsCastShadow }, RecordTables, Composed));
		TestTrue(TEXT("Over class defaults: the mesh component holds values"), Composed.Components.Contains(MeshName) && Composed.Components[MeshName].Header.IsSet());
	}

	// Inherited without values: the prefab level's composed record as compose leaves it when the mesh could not be composed (its bytes could
	// not be decoded, for example)
	{
		FEntityMetaDataComposedRecord Prefab;
		FEntityMetaDataComposedComponent& Undecoded = Prefab.Components.Add(MeshName);
		Undecoded.ClassPath = FTopLevelAssetPath(MeshClass);
		Undecoded.Class = MeshClass;
		Prefab.ComponentOrder.Add(MeshName);
		FEntityMetaDataUncomposedComponent& Entry = Prefab.UncomposedComponents.AddDefaulted_GetRef();
		Entry.Name = MeshName;
		Entry.ClassPath = Undecoded.ClassPath;

		FEntityMetaDataComposedRecord Instance;
		TestFalse(TEXT("Instance setting CastShadow: compose returns false"), ResolveTestRecord(&Prefab, { SetsCastShadow }, RecordTables, Instance));
		TestTrue(TEXT("Instance setting CastShadow: the mesh component is still uncomposed"), IsUncomposed(Instance));
		const FEntityMetaDataComposedComponent* Mesh = Instance.Components.Find(MeshName);
		TestTrue(TEXT("Instance setting CastShadow: the mesh component is kept as inherited, without values"), Mesh != nullptr && !Mesh->Header.IsSet() && Mesh->Payload.GetScriptStruct() == nullptr);
		FEntityMetaDataMeshComponentValues Visualization;
		const Read::FReadResult Read = Read::Private::ReadComponentValues(Instance, EIssue::StaleRecord, Visualization);
		TestTrue(*FString::Printf(TEXT("Instance setting CastShadow: the mesh reader is not Valid (status %d)"), int32(Read.Status)), Read.Status != Read::EReadStatus::Valid);

		const FTestComponent Unset
		{
			.Name = MeshName,
			.ClassPath = MeshClassName,
		};
		FEntityMetaDataComposedRecord UnsetInstance;
		TestFalse(TEXT("Instance listing the mesh without values: compose returns false"), ResolveTestRecord(&Prefab, { Unset }, RecordTables, UnsetInstance));
		const FEntityMetaDataComposedComponent* UnsetMesh = UnsetInstance.Components.Find(MeshName);
		TestTrue(TEXT("Instance listing the mesh without values: the mesh component is still uncomposed, without values"), IsUncomposed(UnsetInstance) && UnsetMesh != nullptr && !UnsetMesh->Header.IsSet());
	}

	// Inherited with a parent level's values, built by hand: the derived prefab level's composed record with the mesh holding the base level's
	// values (here the class defaults) and listed uncomposed. Compose never gives this state (a component it could not compose holds no
	// values); the clause of compose that keeps such a mesh unknown is for records built this way
	{
		const FMetaDataUseScope UseScope;
		const Record::FComponentLevel* Defaults = Record::GetDefaultsLevel(*MeshClass);
		UTEST_NOT_NULL("The mesh class has generated structs", Defaults);
		FEntityMetaDataComposedRecord Derived;
		FEntityMetaDataComposedComponent& Kept = Derived.Components.Add(MeshName);
		Kept.ClassPath = FTopLevelAssetPath(MeshClass);
		Kept.Class = MeshClass;
		Kept.Header = Defaults->Header;
		Kept.Payload = Defaults->Payload;
		Derived.ComponentOrder.Add(MeshName);
		FEntityMetaDataUncomposedComponent& Entry = Derived.UncomposedComponents.AddDefaulted_GetRef();
		Entry.Name = MeshName;
		Entry.ClassPath = Kept.ClassPath;
		UTEST_TRUE("Three levels: the derived level's mesh holds the base's values", Kept.Header.IsSet());

		FEntityMetaDataComposedRecord Instance;
		TestFalse(TEXT("Three levels, instance setting CastShadow: compose returns false"), ResolveTestRecord(&Derived, { SetsCastShadow }, RecordTables, Instance));
		TestTrue(TEXT("Three levels, instance setting CastShadow: the mesh component is still uncomposed"), IsUncomposed(Instance));
		FEntityMetaDataMeshComponentValues Visualization;
		const Read::FReadResult Read = Read::Private::ReadComponentValues(Instance, EIssue::StaleRecord, Visualization);
		TestTrue(*FString::Printf(TEXT("Three levels, instance setting CastShadow: the mesh reader is not Valid (status %d)"), int32(Read.Status)), Read.Status != Read::EReadStatus::Valid);

		const FTestComponent Unset
		{
			.Name = MeshName,
			.ClassPath = MeshClassName,
		};
		FEntityMetaDataComposedRecord UnsetInstance;
		TestFalse(TEXT("Three levels, instance listing the mesh without values: compose returns false"), ResolveTestRecord(&Derived, { Unset }, RecordTables, UnsetInstance));
		TestTrue(TEXT("Three levels, instance listing the mesh without values: the mesh component is still uncomposed"), IsUncomposed(UnsetInstance));
	}

	// Inherited uncomposed and absent from the inherited components: a parent level that added the mesh itself and could not compose it (no
	// export of its name in its package, or no defaults level for its class) lists it uncomposed, with no component. An instance level adding
	// a mesh of that name and class (as a components map written whole adds every name it lists) folds onto the parent's mesh on load
	// (KEB_ArchetypeByClassAndName): read over class defaults instead, the mesh would answer the class's values as Valid
	{
		FEntityMetaDataComposedRecord Prefab;
		FEntityMetaDataUncomposedComponent& Entry = Prefab.UncomposedComponents.AddDefaulted_GetRef();
		Entry.Name = MeshName;
		Entry.ClassPath = FTopLevelAssetPath(MeshClass);
		FEntityMetaDataComposedRecord Instance;
		const bool bComposed = ResolveTestRecord(&Prefab, { SetsCastShadow }, RecordTables, Instance);
		FEntityMetaDataMeshComponentValues Visualization;
		const Read::FReadResult Read = Read::Private::ReadComponentValues(Instance, bComposed ? EIssue::None : EIssue::StaleRecord, Visualization);
		AddInfo(FString::Printf(TEXT("Inherited uncomposed and absent, instance adding the mesh: compose %d, still uncomposed %d, reader status %d"), int32(bComposed), int32(IsUncomposed(Instance)), int32(Read.Status)));
		TestFalse(TEXT("Inherited uncomposed and absent, instance adding the mesh: compose returns false"), bComposed);
		TestTrue(TEXT("Inherited uncomposed and absent, instance adding the mesh: the mesh component is still uncomposed"), IsUncomposed(Instance));
		TestTrue(*FString::Printf(TEXT("Inherited uncomposed and absent, instance adding the mesh: the mesh reader is not Valid (status %d)"), int32(Read.Status)), Read.Status != Read::EReadStatus::Valid);
	}

	// The same, with the instance level listing the mesh as replacing the inherited one: only over an entry naming another, known, class does
	// loading create the mesh from its class defaults
	struct FReplacingCase
	{
		const TCHAR* Name;
		FTopLevelAssetPath EntryClass;
		bool bComposes;
	};
	for (const FReplacingCase& Case : {
		FReplacingCase{ TEXT("Listed as replacing, over an entry of another class"), FTopLevelAssetPath(UObject::StaticClass()), true },
		FReplacingCase{ TEXT("Listed as replacing, over an entry with no class"), FTopLevelAssetPath(), false },
		FReplacingCase{ TEXT("Listed as replacing, over an entry of the mesh's class"), FTopLevelAssetPath(MeshClass), false } })
	{
		FEntityMetaDataComposedRecord Prefab;
		FEntityMetaDataUncomposedComponent& Entry = Prefab.UncomposedComponents.AddDefaulted_GetRef();
		Entry.Name = MeshName;
		Entry.ClassPath = Case.EntryClass;
		FEntityMetaDataComposedRecord Instance;
		const bool bComposed = ResolveTestRecord(&Prefab, { SetsCastShadow }, RecordTables, Instance, { MeshName });
		TestEqual(*FString::Printf(TEXT("%s: compose returns %d"), Case.Name, int32(Case.bComposes)), bComposed, Case.bComposes);
		TestEqual(*FString::Printf(TEXT("%s: the mesh component is uncomposed %d"), Case.Name, int32(!Case.bComposes)), IsUncomposed(Instance), !Case.bComposes);
		const FEntityMetaDataComposedComponent* Mesh = Instance.Components.Find(MeshName);
		if (Case.bComposes)
		{
			TestTrue(*FString::Printf(TEXT("%s: the mesh component holds values"), Case.Name), Mesh != nullptr && Mesh->Header.IsSet());
		}
	}

	// A parent level whose component list could not be read at all: bComponentListUnknown set, and the mesh it added is missing from the
	// inherited components. An instance level adding the mesh composes false, the mesh is listed uncomposed under its name and the flag
	// carries down: the reader answers Unavailable, as for a named entry
	{
		FEntityMetaDataComposedRecord Prefab;
		Prefab.bComponentListUnknown = true;
		FEntityMetaDataComposedRecord Instance;
		const bool bComposed = ResolveTestRecord(&Prefab, { SetsCastShadow }, RecordTables, Instance);
		FEntityMetaDataMeshComponentValues Visualization;
		const Read::FReadResult Read = Read::Private::ReadComponentValues(Instance, bComposed ? EIssue::None : EIssue::StaleRecord, Visualization);
		TestFalse(TEXT("Inherited components unreadable (bComponentListUnknown), instance adding the mesh: compose returns false"), bComposed);
		TestTrue(TEXT("Inherited components unreadable, instance adding the mesh: the unknown component list carries down"), Instance.bComponentListUnknown);
		TestTrue(TEXT("Inherited components unreadable, instance adding the mesh: the mesh component is uncomposed under its name"), IsUncomposed(Instance));
		TestEqual(TEXT("Inherited components unreadable, instance adding the mesh: the mesh reader is Unavailable"), int32(Read.Status), int32(Read::EReadStatus::Unavailable));
	}
	return true;
}

/**
 * A component a level could not compose over an inherited component of its name holds no values: never the parent level's values.
 *
 * The prefab level: a mesh component Mesh of the cube class that sets CastShadow, composed over class defaults (Mesh holds values). Over it,
 * an instance level composed for real (ComposeEntityRecordLevel), in two cases:
 *   - the instance's bytes for Mesh cannot be decoded (its header bytes are one byte, not a header): Mesh is listed uncomposed and kept
 *     without values, in the instance level's class;
 *   - the instance's package saves Mesh with a class that is not in memory, in a package that exists (so loading does not drop it as
 *     gone): Mesh is listed uncomposed with that class, and the inherited Mesh loses its values (it keeps the cube class).
 * In both, compose returns false, Mesh has no header and no payload, and the mesh reader answers Unavailable (with the parent level's values,
 * it would answer Stale with the prefab's values, which loading does not read).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposeUncomposedOverInheritedTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Compose.UncomposedOverInherited", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposeUncomposedOverInheritedTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// Levels captured outside a save: the tests' simulated save says what is saved
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save;
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::RecordRulesChange;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the test, built on its cube mesh component,")))
	{
		return true;
	}
	UClass* MeshClass = LoadObject<UClass>(nullptr, MeshClassPath);
	UTEST_NOT_NULL("The cube mesh component class (VerseEngineAssets)", MeshClass);
	FTestRecordTables RecordTables;
	const FName MeshName(TEXT("ComposeUncomposedOverInheritedTest_Mesh"));
	const FName MeshClassName(*MeshClass->GetPathName());

	// The prefab level: Mesh's CastShadow set to the opposite of its default, saved over the class defaults
	FTestComponent PrefabMesh
	{
		.Name = MeshName,
		.ClassPath = MeshClassName,
	};
	{
		const FBoolProperty* CastShadow = CastField<FBoolProperty>(UE::EntityMetaData::Rules::FindPropertyByVerseName(*MeshClass, TEXT("CastShadow")));
		UTEST_NOT_NULL("The mesh class's CastShadow", CastShadow);
		const FMetaDataUseScope UseScope;
		const Record::FComponentLevel* Defaults = Record::GetDefaultsLevel(*MeshClass);
		UTEST_NOT_NULL("The mesh class has generated structs", Defaults);
		Record::FComponentLevel DefaultsParent;
		DefaultsParent.Header = Defaults->Header;
		DefaultsParent.Payload = Defaults->Payload;
		verse::component* Setting = NewObject<verse::component>(GetTransientPackage(), MeshClass, NAME_None, RF_Transient);
		ON_SCOPE_EXIT
		{
			Setting->MarkAsGarbage();
		};
		CastShadow->SetPropertyValue_InContainer(Setting, !CastShadow->GetPropertyValue_InContainer(MeshClass->GetDefaultObject()));
		MarkOverridden(*CastShadow, *Setting);
		Record::FComponentLevel Level;
		UTEST_TRUE("The prefab level was captured", Write::CaptureComponentLevel(Save.GetContext(), *Setting, Level));
		UTEST_TRUE("The prefab level was saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MeshClass, DefaultsParent, Level, RecordTables.Tables, PrefabMesh.Header, PrefabMesh.Payload));
	}
	FEntityMetaDataComposedRecord Prefab;
	UTEST_TRUE("The prefab level composes", ResolveTestRecord(nullptr, { PrefabMesh }, RecordTables, Prefab));
	UTEST_TRUE("The prefab level's Mesh holds values", Prefab.Components.Contains(MeshName) && Prefab.Components[MeshName].Header.IsSet() && Prefab.Components[MeshName].Payload.GetScriptStruct() != nullptr);

	struct FCase
	{
		const TCHAR* Name;
		FTestComponent Instance;
		FTopLevelAssetPath EntryClass;
	};
	const TCHAR* const ExistingPackage = TEXT("/Engine/BasicShapes/Cube");
	UTEST_TRUE("The package of the class that is not in memory exists", FPackageName::DoesPackageExist(ExistingPackage));
	const FName MissingClassName(*FString::Printf(TEXT("%s.ComposeUncomposedOverInheritedTest_NoSuchClass"), ExistingPackage));
	const FCase Cases[] =
	{
		{
			TEXT("Bytes not decoded"),
			FTestComponent{ .Name = MeshName, .ClassPath = MeshClassName, .Header = { 0xFF } },
			FTopLevelAssetPath(MeshClass),
		},
		{
			TEXT("Class not in memory"),
			FTestComponent{ .Name = MeshName, .ClassPath = MissingClassName },
			FTopLevelAssetPath(MissingClassName.ToString()),
		},
	};
	AddExpectedMessagePlain(TEXT("bytes are in format"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	AddExpectedMessagePlain(TEXT("could not be resolved: a class its values name is missing, or its bytes are unreadable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	AddExpectedMessagePlain(TEXT("which is not in memory; it is left out"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	for (const FCase& Case : Cases)
	{
		FEntityMetaDataComposedRecord Instance;
		TestFalse(*FString::Printf(TEXT("%s: compose returns false"), Case.Name), ResolveTestRecord(&Prefab, { Case.Instance }, RecordTables, Instance));
		const FEntityMetaDataUncomposedComponent* Entry = Instance.UncomposedComponents.FindByPredicate([MeshName](const FEntityMetaDataUncomposedComponent& Uncomposed) { return Uncomposed.Name == MeshName; });
		TestTrue(*FString::Printf(TEXT("%s: Mesh is listed uncomposed, with the class the instance's package names"), Case.Name), Entry != nullptr && Entry->ClassPath == Case.EntryClass);
		const FEntityMetaDataComposedComponent* Mesh = Instance.Components.Find(MeshName);
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s: Mesh is kept (loading creates it)"), Case.Name), Mesh);
		TestTrue(*FString::Printf(TEXT("%s: Mesh holds no values (no header, no payload), not the prefab's"), Case.Name), !Mesh->Header.IsSet() && Mesh->Payload.GetScriptStruct() == nullptr);
		TestTrue(*FString::Printf(TEXT("%s: Mesh keeps a mesh class (the instance level's, or the inherited one when the instance's is not in memory): %s"), Case.Name, *Mesh->ClassPath.ToString()), Mesh->ClassPath == FTopLevelAssetPath(MeshClass));
		FEntityMetaDataMeshComponentValues Visualization;
		Visualization.TranslucencySortPriority = 4321;
		const Read::FReadResult Read = Read::Private::ReadComponentValues(Instance, EIssue::StaleRecord, Visualization);
		TestEqual(*FString::Printf(TEXT("%s: the mesh reader is Unavailable"), Case.Name), int32(Read.Status), int32(Read::EReadStatus::Unavailable));
		TestEqual(*FString::Printf(TEXT("%s: the output is untouched"), Case.Name), Visualization.TranslucencySortPriority, int64(4321));
	}
	return true;
}

/**
 * A level that sets only some members of a struct the parent level holds stale does not make the struct known: loading reads the other
 * members from the parent level, whose values the record lacks.
 *
 * On the transform component (its local transform, a struct of Translation, Rotation and Scale):
 *   - the prefab level saved the local transform while the record rules did not record it (written as that level wrote it: kept among its
 *     unrecorded saved values), recorded since: its transform has the local transform among its stale fields, and the transform reader is
 *     Stale;
 *   - an instance level over it that sets only Translation (an override on that member alone): its own level resolves, Translation holds the
 *     instance's value, but the local transform stays a stale field and the reader is Stale, not Valid;
 *   - an instance level that sets every member (Translation, Rotation and Scale): the local transform is known again, the reader is Valid.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposeStaleStructMemberSetTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Compose.StaleStructMemberSet", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposeStaleStructMemberSetTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// Levels captured outside a save: the tests' simulated save says what is saved
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save;
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::RecordRulesChange;

	UClass* TransformClass = verse::transform_component::StaticClass();
	const FStructProperty* Local = CastField<FStructProperty>(UE::EntityMetaData::Rules::FindPropertyByVerseName(*TransformClass, verse::transform_component::GetLocalTransformVerseName()));
	UTEST_NOT_NULL("The transform component's local transform", Local);
	UTEST_TRUE("The transform component's local transform, a struct", Local->Struct != nullptr);
	// The members by their Verse names: the local transform is a Verse struct, whose UE field names are mangled
	using UE::EntityMetaData::Tests::Utils::FindByVerseName;
	const FStructProperty* Translation = CastField<FStructProperty>(FindByVerseName(Local->Struct, TEXT("Translation")));
	const FProperty* Rotation = FindByVerseName(Local->Struct, TEXT("Rotation"));
	const FProperty* Scale = FindByVerseName(Local->Struct, TEXT("Scale"));
	if (!TestTrue(TEXT("The local transform's Translation (a struct), Rotation and Scale"), Translation != nullptr && Translation->Struct != nullptr && Rotation != nullptr && Scale != nullptr) || Translation == nullptr)
	{
		TArray<FString> Fields;
		for (TFieldIterator<FProperty> It(Local->Struct); It; ++It)
		{
			Fields.Add(FString::Printf(TEXT("%s (%s)"), *It->GetName(), *It->GetClass()->GetName()));
		}
		AddInfo(FString::Printf(TEXT("The local transform's struct %s has: %s"), *Local->Struct->GetPathName(), *FString::Join(Fields, TEXT(", "))));
		return false;
	}
	const FDoubleProperty* Up = CastField<FDoubleProperty>(FindByVerseName(Translation->Struct, TEXT("Up")));
	UTEST_NOT_NULL("The translation's Up", Up);
	const FName LocalPath = Local->GetFName();
	constexpr double SetUp = 321.0;
	FTestRecordTables RecordTables;
	const FName TransformName(TEXT("ComposeStaleStructMemberSetTest_Transform"));
	const FName TransformClassName(*TransformClass->GetPathName());

	Record::FComponentLevel DefaultsParent;
	{
		const FMetaDataUseScope UseScope;
		const Record::FComponentLevel* Defaults = Record::GetDefaultsLevel(*TransformClass);
		UTEST_NOT_NULL("The transform class's defaults level", Defaults);
		UTEST_TRUE("The transform class has generated structs recording the local transform", Defaults->Payload.GetScriptStruct() != nullptr && Defaults->Payload.GetScriptStruct()->FindPropertyByName(LocalPath) != nullptr);
		DefaultsParent.Header = Defaults->Header;
		DefaultsParent.Payload = Defaults->Payload;
	}

	// The prefab level: nothing set, its unrecorded saved values made to name the local transform (saved before the rules recorded it)
	FTestComponent PrefabTransform
	{
		.Name = TransformName,
		.ClassPath = TransformClassName,
	};
	{
		verse::component* PrefabSource = NewObject<verse::component>(GetTransientPackage(), TransformClass, NAME_None, RF_Transient);
		ON_SCOPE_EXIT
		{
			PrefabSource->MarkAsGarbage();
		};
		Record::FComponentLevel PrefabLevel;
		UTEST_TRUE("The prefab level was captured, with a header", Write::CaptureComponentLevel(Save.GetContext(), *PrefabSource, PrefabLevel) && PrefabLevel.Header.IsSet());
		SetUnrecordedSavedValues({ HashPropertyPath(Local->GetName()) }, PrefabLevel.Header);
		// The level saved nothing unrecorded, so the capture did not mark the list as written: marked here (Replace), as the capture marks a
		// list it fills, so that the bytes hold it
		{
			const FProperty* ListField = FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GetUnrecordedSavedValuesFieldName());
			FOverriddenPropertyNode& HeaderRoot = PrefabLevel.HeaderOverrides.GetRootOverriddenPropertyNode();
			if (HeaderRoot.GetOperation() == EOverriddenPropertyOperation::None)
			{
				HeaderRoot.SetOperation(EOverriddenPropertyOperation::Modified);
			}
			if (HeaderRoot.GetOperation() != EOverriddenPropertyOperation::Replace)
			{
				PrefabLevel.HeaderOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Replace, HeaderRoot, FOverriddenPropertyNodeID(ListField));
			}
		}
		UTEST_TRUE("The prefab level was saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*TransformClass, DefaultsParent, PrefabLevel, RecordTables.Tables, PrefabTransform.Header, PrefabTransform.Payload));
	}
	FEntityMetaDataComposedRecord PrefabRecord;
	TestFalse(TEXT("Prefab level: the record is stale (does not resolve)"), ResolveTestRecord(nullptr, { PrefabTransform }, RecordTables, PrefabRecord));
	const FEntityMetaDataComposedComponent* PrefabComposed = PrefabRecord.Components.Find(TransformName);
	UTEST_NOT_NULL("Prefab level: the transform is composed", PrefabComposed);
	UTEST_TRUE("Prefab level: the transform holds values, the local transform among its stale fields", PrefabComposed->Header.IsSet() && PrefabComposed->StaleFields.Contains(LocalPath));
	{
		FEntityMetaDataTransformComponentValues Values;
		const Read::FReadResult Read = Read::Private::ReadComponentValues(PrefabRecord, EIssue::StaleRecord, Values);
		TestTrue(TEXT("Prefab level: the transform reader is Stale, naming the local transform"), Read.Status == Read::EReadStatus::Stale && Read.StaleFields.Contains(LocalPath));
	}
	Record::FComponentLevel InstanceParent;
	InstanceParent.Header = PrefabComposed->Header;
	InstanceParent.Payload = PrefabComposed->Payload;

	struct FCase
	{
		const TCHAR* Name;
		TArray<const FProperty*> Members;
		bool bKnown;
	};
	const FCase Cases[] =
	{
		{ TEXT("Translation only"), { Translation }, false },
		{ TEXT("Every member"), { Translation, Rotation, Scale }, true },
	};
	for (const FCase& Case : Cases)
	{
		// The instance level: Translation's Up set, and an override on each member of the case alone (as an edit of that member records it)
		verse::component* InstanceSource = NewObject<verse::component>(GetTransientPackage(), TransformClass, NAME_None, RF_Transient);
		ON_SCOPE_EXIT
		{
			InstanceSource->MarkAsGarbage();
		};
		if (!FOverridableManager::Get().IsEnabled(InstanceSource))
		{
			FOverridableManager::Get().Enable(InstanceSource);
		}
		void* LocalValue = Local->ContainerPtrToValuePtr<void>(InstanceSource);
		Up->SetPropertyValue_InContainer(Translation->ContainerPtrToValuePtr<void>(LocalValue), SetUp);
		for (const FProperty* Member : Case.Members)
		{
			const FPropertyVisitorInfo Infos[] = { FPropertyVisitorInfo(Local), FPropertyVisitorInfo(Member) };
			const FPropertyVisitorPath Path(MakeArrayView(Infos));
			FOverridableManager::Get().PreOverrideProperty(InstanceSource, Path, EPropertyChangeType::ValueSet);
			FOverridableManager::Get().PostOverrideProperty(InstanceSource, Path, EPropertyChangeType::ValueSet);
		}
		Record::FComponentLevel InstanceLevel;
		UTEST_TRUE(*FString::Printf(TEXT("%s: the instance level was captured"), Case.Name), Write::CaptureComponentLevel(Save.GetContext(), *InstanceSource, InstanceLevel));
		// The case's premise: the local transform is set member by member at the instance level, not whole
		{
			const FProperty* PayloadLocal = InstanceLevel.Payload.GetScriptStruct() != nullptr ? InstanceLevel.Payload.GetScriptStruct()->FindPropertyByName(LocalPath) : nullptr;
			const FOverriddenPropertyNode& Root = InstanceLevel.PayloadOverrides.GetRootOverriddenPropertyNode();
			const FOverriddenPropertyNode* LocalNode = PayloadLocal != nullptr ? Root.FindNode(FOverriddenPropertyNodeID(PayloadLocal)) : nullptr;
			AddInfo(FString::Printf(TEXT("%s: captured root operation %d, local transform operation %d with %d member nodes"), Case.Name, int32(Root.GetOperation()), LocalNode != nullptr ? int32(LocalNode->GetOperation()) : -1, LocalNode != nullptr ? LocalNode->GetSubPropertyNodes().Num() : -1));
			UTEST_TRUE(*FString::Printf(TEXT("%s: the instance level sets the local transform member by member (premise)"), Case.Name), Root.GetOperation() != EOverriddenPropertyOperation::Replace && LocalNode != nullptr && LocalNode->GetOperation() != EOverriddenPropertyOperation::Replace && LocalNode->GetOperation() != EOverriddenPropertyOperation::Add && LocalNode->GetSubPropertyNodes().Num() == Case.Members.Num());
		}
		FTestComponent Instance
		{
			.Name = TransformName,
			.ClassPath = TransformClassName,
		};
		UTEST_TRUE(*FString::Printf(TEXT("%s: the instance level was saved"), Case.Name), UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*TransformClass, InstanceParent, InstanceLevel, RecordTables.Tables, Instance.Header, Instance.Payload));
		// The decoded level keeps the member nodes, which compose reads
		{
			const FMetaDataUseScope UseScope;
			Record::FComponentLevel Decoded;
			if (TestTrue(*FString::Printf(TEXT("%s: the instance level decodes"), Case.Name), Record::DecodeComponentLevel(*TransformClass, Instance.Header, Instance.Payload, InstanceParent, FEntityMetaDataExportClasses(), NAME_None, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, Decoded)))
			{
				const FProperty* DecodedLocal = Decoded.Payload.GetScriptStruct() != nullptr ? Decoded.Payload.GetScriptStruct()->FindPropertyByName(LocalPath) : nullptr;
				const FOverriddenPropertyNode* LocalNode = DecodedLocal != nullptr ? Decoded.PayloadOverrides.GetRootOverriddenPropertyNode().FindNode(FOverriddenPropertyNodeID(DecodedLocal)) : nullptr;
				AddInfo(FString::Printf(TEXT("%s: decoded local transform operation %d with %d member nodes"), Case.Name, LocalNode != nullptr ? int32(LocalNode->GetOperation()) : -1, LocalNode != nullptr ? LocalNode->GetSubPropertyNodes().Num() : -1));
			}
		}

		FEntityMetaDataComposedRecord InstanceRecord;
		TestTrue(*FString::Printf(TEXT("%s: the instance's own level resolves (not stale itself)"), Case.Name), ResolveTestRecord(&PrefabRecord, { Instance }, RecordTables, InstanceRecord));
		const FEntityMetaDataComposedComponent* InstanceTransform = InstanceRecord.Components.Find(TransformName);
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s: the transform is composed"), Case.Name), InstanceTransform);
		UTEST_TRUE(*FString::Printf(TEXT("%s: the transform holds values"), Case.Name), InstanceTransform->Header.IsSet());
		const FProperty* ValueField = nullptr;
		const void* ValueLocal = InstanceTransform->FindPayloadValue(verse::transform_component::GetLocalTransformVerseName(), &ValueField);
		UTEST_TRUE(*FString::Printf(TEXT("%s: the record holds the local transform"), Case.Name), ValueLocal != nullptr && ValueField != nullptr && ValueField->SameType(Local));
		TestEqual(*FString::Printf(TEXT("%s: Translation's Up is the instance's"), Case.Name), Up->GetPropertyValue_InContainer(Translation->ContainerPtrToValuePtr<void>(ValueLocal)), SetUp);
		TestEqual(*FString::Printf(TEXT("%s: the local transform is a stale field %d"), Case.Name, int32(!Case.bKnown)), InstanceTransform->StaleFields.Contains(LocalPath), !Case.bKnown);
		FEntityMetaDataTransformComponentValues Values;
		const Read::FReadResult Read = Read::Private::ReadComponentValues(InstanceRecord, EIssue::InheritsStaleRecord, Values);
		if (Case.bKnown)
		{
			TestTrue(*FString::Printf(TEXT("%s: the transform reader is Valid (status %d)"), Case.Name, int32(Read.Status)), Read.Status == Read::EReadStatus::Valid && !Read.HasStaleEntries());
		}
		else
		{
			TestTrue(*FString::Printf(TEXT("%s: the transform reader is Stale, naming the local transform, not Valid (status %d)"), Case.Name, int32(Read.Status)), Read.Status == Read::EReadStatus::Stale && Read.StaleFields.Contains(LocalPath));
		}
	}
	return true;
}

/**
 * A level that changes a container the parent level holds stale element by element does not make the container known: loading applies the
 * saved changes onto the inherited container, whose other elements are the parent level's unknown values. A level that sets the container
 * whole does.
 *
 * On UEntityMetaDataTestOverridableMapHolder, with rules registered for the test that record its map Loot alone (a map of names to ints,
 * tracked entry by entry: ExperimentalOverridableLogic):
 *   - the inherited level: the component, its Loot empty, with Loot among its stale fields (as a parent level that saved Loot before the
 *     rules recorded it composes);
 *   - Element added: a level over it whose payload changes Loot element by element (Loot's node Modified, an Add of the key Gold): Loot holds
 *     Gold, and stays a stale field;
 *   - Replaced: the same value, Loot set whole (Loot's node Replace): Loot is no longer a stale field.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposeStaleContainerChangedByElementTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Compose.StaleContainerChangedByElement", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposeStaleContainerChangedByElementTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::RecordRulesChange;

	UClass* MapHolderClass = UEntityMetaDataTestOverridableMapHolder::StaticClass();
	const FName LootPath = GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestOverridableMapHolder, Loot);
	UTEST_NULL("UEntityMetaDataTestOverridableMapHolder has no rules outside a test", Rules::FindComponentRecordRulesClass(*MapHolderClass));
	const Tests::Hooks::FScopedComponentRecordRules LootRules([]() -> const UClass* { return UEntityMetaDataTestOverridableMapHolder::StaticClass(); }, [LootPath](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [LootPath](const UObject&, const FProperty& Property) { return Property.GetFName() == LootPath; };
		return RecordRules;
	});

	const FEntityMetaDataComponentHeader Header;
	const UScriptStruct* PayloadStruct = Generated::GetPayloadStruct(*MapHolderClass, Header);
	UTEST_NOT_NULL("The payload struct was generated", PayloadStruct);
	const FMapProperty* LootField = CastField<FMapProperty>(PayloadStruct->FindPropertyByName(LootPath));
	UTEST_NOT_NULL("The payload holds Loot", LootField);
	UTEST_TRUE("The payload holds Loot, a map of names to ints", LootField->KeyProp->IsA<FNameProperty>() && LootField->ValueProp->IsA<FIntProperty>());

	// The inherited level, composed by hand: Loot empty and stale
	const FName ComponentName(TEXT("ComposeStaleContainerTest_Holder"));
	FEntityMetaDataComposedRecord Inherited;
	{
		FEntityMetaDataComposedComponent& Component = Inherited.Components.Add(ComponentName);
		Component.ClassPath = FTopLevelAssetPath(MapHolderClass->GetPathName());
		Component.Class = MapHolderClass;
		Component.Header = Header;
		Component.Payload.InitializeAs(PayloadStruct);
		Component.StaleFields.Add(LootPath);
		Inherited.ComponentOrder.Add(ComponentName);
	}
	Record::FComponentLevel Parent;
	Parent.Header = Inherited.Components[ComponentName].Header;
	Parent.Payload = Inherited.Components[ComponentName].Payload;

	const FName GoldKey(TEXT("Gold"));
	const int32 GoldValue = 3;
	struct FCase
	{
		const TCHAR* Name;
		bool bByElement;
		bool bStale;
	};
	const FCase Cases[] =
	{
		{ TEXT("Element added"), true, true },
		{ TEXT("Replaced"), false, false },
	};
	for (const FCase& Case : Cases)
	{
		// The level: Gold added to Loot, with the case's operations
		Record::FComponentLevel Level;
		Level.Header = Parent.Header;
		Level.Payload = Parent.Payload;
		FScriptMapHelper LevelLoot(LootField, LootField->ContainerPtrToValuePtr<void>(Level.Payload.GetMutableMemory()));
		LevelLoot.AddPair(&GoldKey, &GoldValue);
		FOverriddenPropertyNode& Root = Level.PayloadOverrides.GetRootOverriddenPropertyNode();
		Root.SetOperation(EOverriddenPropertyOperation::Modified);
		if (Case.bByElement)
		{
			FOverriddenPropertyNode* LootNode = Level.PayloadOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, Root, FOverriddenPropertyNodeID(LootField));
			Level.PayloadOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Add, *LootNode, FOverriddenPropertyNodeID::FromMapKey(LootField->KeyProp, &GoldKey));
		}
		else
		{
			Level.PayloadOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Replace, Root, FOverriddenPropertyNodeID(LootField));
		}
		FTestRecordTables RecordTables;
		FTestComponent Instance
		{
			.Name = ComponentName,
			.ClassPath = FName(*MapHolderClass->GetPathName()),
		};
		UTEST_TRUE(*FString::Printf(TEXT("%s: the level was saved"), Case.Name), UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MapHolderClass, Parent, Level, RecordTables.Tables, Instance.Header, Instance.Payload));

		// The case's premise: the level read back from its bytes has the case's operations on Loot
		{
			Record::FComponentLevel Decoded;
			UTEST_TRUE(*FString::Printf(TEXT("%s: the level decodes"), Case.Name), Record::DecodeComponentLevel(*MapHolderClass, Instance.Header, Instance.Payload, Parent, FEntityMetaDataExportClasses(), NAME_None, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, Decoded));
			const FProperty* DecodedLoot = Decoded.Payload.GetScriptStruct() != nullptr ? Decoded.Payload.GetScriptStruct()->FindPropertyByName(LootPath) : nullptr;
			const FOverriddenPropertyNode* LootNode = DecodedLoot != nullptr ? Decoded.PayloadOverrides.GetRootOverriddenPropertyNode().FindNode(FOverriddenPropertyNodeID(DecodedLoot)) : nullptr;
			const FOverriddenPropertyNode* GoldNode = LootNode != nullptr ? LootNode->FindNode(FOverriddenPropertyNodeID::FromMapKey(LootField->KeyProp, &GoldKey)) : nullptr;
			if (Case.bByElement)
			{
				UTEST_TRUE(*FString::Printf(TEXT("%s: Loot is changed element by element (premise: Loot %d, Gold %d)"), Case.Name, LootNode != nullptr ? int32(LootNode->GetOperation()) : -1, GoldNode != nullptr ? int32(GoldNode->GetOperation()) : -1), LootNode != nullptr && LootNode->GetOperation() == EOverriddenPropertyOperation::Modified && GoldNode != nullptr && GoldNode->GetOperation() == EOverriddenPropertyOperation::Add);
			}
			else
			{
				UTEST_TRUE(*FString::Printf(TEXT("%s: Loot is set whole (premise: Loot %d)"), Case.Name, LootNode != nullptr ? int32(LootNode->GetOperation()) : -1), LootNode != nullptr && LootNode->GetOperation() == EOverriddenPropertyOperation::Replace);
			}
		}

		FEntityMetaDataComposedRecord Composed;
		TestTrue(*FString::Printf(TEXT("%s: the level resolves (not stale itself)"), Case.Name), ResolveTestRecord(&Inherited, { Instance }, RecordTables, Composed));
		const FEntityMetaDataComposedComponent* Holder = Composed.Components.Find(ComponentName);
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s: the component is composed"), Case.Name), Holder);
		UTEST_TRUE(*FString::Printf(TEXT("%s: the component holds values"), Case.Name), Holder->Header.IsSet() && Holder->Payload.GetScriptStruct() != nullptr);
		const FMapProperty* ComposedLoot = CastField<FMapProperty>(Holder->Payload.GetScriptStruct()->FindPropertyByName(LootPath));
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s: the composed payload holds Loot"), Case.Name), ComposedLoot);
		FScriptMapHelper ComposedLootValue(ComposedLoot, ComposedLoot->ContainerPtrToValuePtr<void>(Holder->Payload.GetMemory()));
		const int32* ComposedGold = reinterpret_cast<const int32*>(ComposedLootValue.FindValueFromHash(&GoldKey));
		TestTrue(*FString::Printf(TEXT("%s: Loot holds the level's Gold"), Case.Name), ComposedLootValue.Num() == 1 && ComposedGold != nullptr && *ComposedGold == GoldValue);
		TestEqual(*FString::Printf(TEXT("%s: Loot is a stale field %d"), Case.Name, int32(Case.bStale)), Holder->StaleFields.Contains(LootPath), Case.bStale);
	}
	return true;
}

/**
 * A component a level added in place of the inherited component of its name (FEntityMetaDataRecordDecoded::ComponentsReplacingInherited),
 * whose class loading removes, makes the level not representable: loading never instances the replaced inherited component there, so the
 * record, which leaves the added component out, would otherwise keep the inherited one with its parent level's values. An added component
 * of such a class that replaces nothing is simply absent on load: the level stays representable.
 *
 * Built by hand: the inherited level holds a component C (a UEntityMetaDataTestOverridableMapHolder with record rules registered for the
 * test); the level adds a component under C's name whose export class is removed on load, in two ways:
 *   - InstanceOnlyRemoved: a class path with an instance-only class redirect removing it (Type_Class | Category_InstanceOnly |
 *     Category_Removed, as LinkerLoad registers one);
 *   - Missing: a class path of a script package that does not exist.
 * Per way, the level is composed three times: with C listed in ComponentsReplacingInherited (not representable) and without
 * (representable); and with C listed while the inherited level no longer holds a component of C's name (its prefab deleted it after the
 * level was saved): representable, without C, as loading has no component of that name either (not measured against loading here).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposeReplacementOfRemovedClassTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Compose.ReplacementOfRemovedClass", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposeReplacementOfRemovedClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::RecordRulesChange;

	UClass* MapHolderClass = UEntityMetaDataTestOverridableMapHolder::StaticClass();
	UTEST_NULL("UEntityMetaDataTestOverridableMapHolder has no rules outside a test", Rules::FindComponentRecordRulesClass(*MapHolderClass));
	const Tests::Hooks::FScopedComponentRecordRules MapHolderRules([]() -> const UClass* { return UEntityMetaDataTestOverridableMapHolder::StaticClass(); }, [](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return Property.GetFName() == GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestOverridableMapHolder, Loot); };
		return RecordRules;
	});
	const FEntityMetaDataComponentHeader Header;
	const UScriptStruct* PayloadStruct = Generated::GetPayloadStruct(*MapHolderClass, Header);
	UTEST_NOT_NULL("The payload struct was generated", PayloadStruct);

	// The inherited level, composed by hand: C, with values
	const FName ComponentName(TEXT("ComposeReplacementTest_C"));
	FEntityMetaDataComposedRecord Inherited;
	{
		FEntityMetaDataComposedComponent& Component = Inherited.Components.Add(ComponentName);
		Component.ClassPath = FTopLevelAssetPath(MapHolderClass->GetPathName());
		Component.Class = MapHolderClass;
		Component.Header = Header;
		Component.Payload.InitializeAs(PayloadStruct);
		Inherited.ComponentOrder.Add(ComponentName);
	}

	// The inherited level without C: what the level inherits once its prefab deleted C
	const FEntityMetaDataComposedRecord InheritedWithoutC;

	// The level: an Add of C's name (the map delta's Add, whatever the inherited level holds), of InClassPath, over InInherited, listed as
	// replacing the inherited component when bInReplacing
	auto ComposeLevel = [ComponentName](const FEntityMetaDataComposedRecord& InInherited, const FString& InClassPath, bool bInReplacing, FEntityMetaDataComposedRecord& OutComposed) -> bool
	{
		FTestRecordTables RecordTables;
		FEntityMetaDataSavedComponentLevelMap InheritedMap;
		for (const FName Name : InInherited.ComponentOrder)
		{
			InheritedMap.Components.Add(Name);
		}
		FEntityMetaDataSavedComponentLevelMap Map = InheritedMap;
		// The level's own entry of C's name, whatever the inherited level holds: the Add below writes that entry, and writes nothing for a key
		// the encoded map does not hold
		Map.Components.FindOrAdd(ComponentName);
		FOverriddenPropertySet MapOverrides;
		FOverriddenPropertyNode& MapRoot = MapOverrides.GetRootOverriddenPropertyNode();
		MapRoot.SetOperation(EOverriddenPropertyOperation::Modified);
		const FMapProperty* MapProperty = CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentLevelMap::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentLevelMap, Components)));
		FOverriddenPropertyNode* MapNode = MapOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, MapRoot, FOverriddenPropertyNodeID(MapProperty));
		MapOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Add, *MapNode, FOverriddenPropertyNodeID::FromMapKey(MapProperty->KeyProp, &ComponentName));
		FEntityMetaDataSavedRecord LevelRecord;
		if (!Record::EncodeStructDelta(*FEntityMetaDataSavedComponentLevelMap::StaticStruct(), &Map, &InheritedMap, MapOverrides, RecordTables.Tables, LevelRecord.ComponentsDelta.Bytes))
		{
			return false;
		}
		LevelRecord.NameTable = RecordTables.NameTable;
		LevelRecord.AssetPathTable = RecordTables.AssetPathTable;
		if (bInReplacing)
		{
			LevelRecord.Decoded.ComponentsReplacingInherited.Add(ComponentName);
		}
		LevelRecord.Decoded.ExportClasses.Emplace().ClassesByExportKey.Add(ComponentName.ToString(), FSoftClassPath(InClassPath));
		Compose::ComposeEntityRecordLevel(&InInherited, LevelRecord, OutComposed);
		return true;
	};

	const FString RemovedClassPath(TEXT("/Script/EntityMetaData.EntityMetaDataTestRemovedOnLoadComponent"));
	const FString MissingClassPath(TEXT("/Script/EntityMetaDataTestMissingModule.EntityMetaDataTestMissingComponent"));
	for (const bool bRedirect : { true, false })
	{
		const TCHAR* Way = bRedirect ? TEXT("InstanceOnlyRemoved") : TEXT("Missing");
		TArray<FCoreRedirect> RedirectList;
		if (bRedirect)
		{
			// As LinkerLoad.cpp registers an instance-only ActiveClassRedirects entry without a new class name
			RedirectList.Emplace(ECoreRedirectFlags::Type_Class | ECoreRedirectFlags::Category_InstanceOnly | ECoreRedirectFlags::Category_Removed, RemovedClassPath, FName(NAME_None).ToString());
		}
		const FScopedRedirects Redirects(RedirectList);
		const FString& ClassPath = bRedirect ? RemovedClassPath : MissingClassPath;
		for (const bool bReplacing : { true, false })
		{
			const FString Label = FString::Printf(TEXT("%s, %s"), Way, bReplacing ? TEXT("replacing the inherited component") : TEXT("replacing nothing"));
			FEntityMetaDataComposedRecord Composed;
			if (!TestTrue(*(Label + TEXT(": the level was written")), ComposeLevel(Inherited, ClassPath, bReplacing, Composed)))
			{
				continue;
			}
			const bool bNotRepresentable = EnumHasAnyFlags(Composed.Issues, EIssue::NotRepresentable);
			AddInfo(FString::Printf(TEXT("%s: issues %s; components %s"), *Label, *LexToString(Composed.Issues), *FString::JoinBy(Composed.ComponentOrder, TEXT(", "), [](FName Name) { return Name.ToString(); })));
			TestEqual(*FString::Printf(TEXT("%s: not representable exactly when the added component replaced the inherited one"), *Label), bNotRepresentable, bReplacing);
		}
		// Listed as replacing, but nothing of C's name is inherited any more: representable, no component C
		const FString Label = FString::Printf(TEXT("%s, listed as replacing, no inherited component of the name"), Way);
		FEntityMetaDataComposedRecord Composed;
		if (TestTrue(*(Label + TEXT(": the level was written")), ComposeLevel(InheritedWithoutC, ClassPath, /*bInReplacing*/ true, Composed)))
		{
			AddInfo(FString::Printf(TEXT("%s: issues %s; components %s"), *Label, *LexToString(Composed.Issues), *FString::JoinBy(Composed.ComponentOrder, TEXT(", "), [](FName Name) { return Name.ToString(); })));
			TestFalse(*FString::Printf(TEXT("%s: representable"), *Label), EnumHasAnyFlags(Composed.Issues, EIssue::NotRepresentable));
			TestTrue(*FString::Printf(TEXT("%s: no component of C's name"), *Label), !Composed.Components.Contains(ComponentName) && !Composed.ComponentOrder.Contains(ComponentName));
		}
	}
	return true;
}

namespace UE::EntityMetaData::Tests::PropertyRedirects
{

using namespace UE::EntityMetaData::Generated;

static const TCHAR* const MeshClassPath = TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube");
static const TCHAR* const RedirectSource = TEXT("SceneGraph.EditorWorkflows.EntityMetaData.Parity.PropertyRedirects");

/** A property redirect on InClass, built the way FProperty::FindRedirectedPropertyName looks it up. */
static FCoreRedirect MakePropertyRedirect(const UClass& InClass, FName InOldName, FName InNewName)
{
	const FName PackageName = InClass.GetOutermost()->GetFName();
	return FCoreRedirect(ECoreRedirectFlags::Type_Property, FCoreRedirectObjectName(InOldName, InClass.GetFName(), PackageName), FCoreRedirectObjectName(InNewName, InClass.GetFName(), PackageName));
}

/** Registers Redirects for the scope, and brings the redirects mirrored onto the generated structs up to date (RefreshMirroredPropertyRedirects). */
struct FScopedRedirects
{
	TArray<FCoreRedirect> Redirects;

	explicit FScopedRedirects(TArray<FCoreRedirect> InRedirects)
		: Redirects(MoveTemp(InRedirects))
	{
		FCoreRedirects::AddRedirectList(Redirects, RedirectSource);
		RefreshMirroredPropertyRedirects();
	}

	~FScopedRedirects()
	{
		FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
		RefreshMirroredPropertyRedirects();
	}
};

/**
 * What loading gives: a new object of InClass reading the tagged properties in InTagged (UStruct::SerializeTaggedProperties, as a package
 * load does for every object), as the text of the properties named InVerseNames.
 */
static TArray<FString> LoadAsObject(UClass& InClass, TArray<uint8>& InTagged, TConstArrayView<FName> InVerseNames)
{
	UObject* Loaded = NewObject<UObject>(GetTransientPackage(), &InClass, NAME_None, RF_Transient);
	{
		FObjectReader Reader(InTagged);
		FStructuredArchiveFromArchive StructuredReader(Reader);
		InClass.SerializeTaggedProperties(StructuredReader.GetSlot(), reinterpret_cast<uint8*>(Loaded), &InClass, reinterpret_cast<uint8*>(InClass.GetDefaultObject()));
	}
	TArray<FString> Texts;
	for (FName VerseName : InVerseNames)
	{
		const FProperty* Property = UE::EntityMetaData::Rules::FindPropertyByVerseName(InClass, VerseName);
		FString& Text = Texts.AddDefaulted_GetRef();
		if (Property != nullptr)
		{
			Property->ExportTextItem_InContainer(Text, Loaded, nullptr, nullptr, PPF_None);
		}
	}
	Loaded->MarkAsGarbage();
	return Texts;
}

/**
 * What the metadata gives: a level saved as InHeaderBytes and InPayloadBytes with InTables resolved over InDefaultsComponentLevel (DecodeComponentLevel), as the
 * text of the payload fields named InVerseNames.
 */
static TArray<FString> ResolveAsMetaData(const UClass& InClass, const Record::FComponentLevel& InDefaultsComponentLevel, TConstArrayView<uint8> InHeaderBytes, TConstArrayView<uint8> InPayloadBytes, const Record::FRecordTables& InTables, TConstArrayView<FName> InVerseNames, bool& bOutResolved)
{
	Record::FComponentLevel Level;
	bOutResolved = Record::DecodeComponentLevel(InClass, InHeaderBytes, InPayloadBytes, InDefaultsComponentLevel, FEntityMetaDataExportClasses(), NAME_None, Record::EInheritedSubObjectClasses::FromParentLevel, InTables, Level);
	TArray<FString> Texts;
	for (FName VerseName : InVerseNames)
	{
		FString& Text = Texts.AddDefaulted_GetRef();
		const UClass* Owner = &InClass;
		const FProperty* ClassProperty = UE::EntityMetaData::Rules::FindPropertyByVerseName(*Owner, VerseName);
		const FProperty* Field = bOutResolved && ClassProperty != nullptr ? Level.Payload.GetScriptStruct()->FindPropertyByName(ClassProperty->GetFName()) : nullptr;
		if (Field != nullptr)
		{
			Field->ExportTextItem_InContainer(Text, Level.Payload.GetMemory(), nullptr, nullptr, PPF_None);
		}
	}
	return Texts;
}

} // namespace UE::EntityMetaData::Tests::PropertyRedirects

/**
 * Property redirects: a component level of a record resolves to what loading gives the component when a
 * property redirect applies to a saved property name, the redirect registered on the class declaring the property (a super of the
 * component's class), as redirects for a class's properties are.
 *
 * On BasicShapes_cube's CastShadow (a bool saved as the opposite of its default) and CustomDepthStencilValue (an int):
 * - no redirect: both read as saved (control);
 * - CastShadow redirected to a name no property has (a removed property): its saved value is dropped;
 * - CastShadow redirected to CustomDepthStencilValue (a property renamed and retyped): the saved bool is read into the int, converted;
 * - an old name redirected to CastShadow (a renamed property, saved before the rename): read into CastShadow;
 * - CastShadow and an old name redirected to it both saved (saved while both were properties, the old one deleted since), in either
 *   order: the later saved tag wins, in loading as in the metadata. Loading has no preference for a property's own name: each tag is
 *   read into the property it resolves to, a saved name that is not the property expected next is looked up among the redirects
 *   (UStruct::SerializeVersionedTaggedProperties), and a later tag overwrites an earlier one. A package writes an
 *   object's tags in its class's property order (the PropertyLink walk in UStruct::SerializeVersionedTaggedProperties), and a record its fields in
 *   its type's order, the class's order for the recorded properties (GetRecordedProperties, MakeGeneratedStruct), so both see the two tags in the
 *   same order: also pinned here.
 * Loading is an object of the class reading the same saved properties (UStruct::SerializeTaggedProperties), written by the class
 * itself with CastShadow its one override, or for the old name by a struct holding it, after the attribute a class writes first
 * (SerializationControlExtensions, none). The metadata resolves the level, written by EncodeComponentLevel, or for the old name by a
 * generated struct holding it.
 *
 * Loading looks a saved name up among the redirects only when it is not the property it expects next in its class's order: a
 * redirect from a name that is still a property is skipped when that property is saved right after the previous saved one. The
 * metadata, which does not know every property an object saved, looks every saved name up; the cases above save CastShadow alone,
 * as a component level saves its few overrides.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataPropertyRedirectsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.PropertyRedirects", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataPropertyRedirectsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::PropertyRedirects;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the test, built on its cube mesh component,")))
	{
		return true;
	}
	UClass* MeshClass = LoadObject<UClass>(nullptr, MeshClassPath);
	UTEST_NOT_NULL("The cube mesh component class (VerseEngineAssets)", MeshClass);
	const FBoolProperty* CastShadow = CastField<FBoolProperty>(UE::EntityMetaData::Rules::FindPropertyByVerseName(*MeshClass, TEXT("CastShadow")));
	const FProperty* Stencil = UE::EntityMetaData::Rules::FindPropertyByVerseName(*MeshClass, TEXT("CustomDepthStencilValue"));
	UTEST_NOT_NULL("The mesh class has a bool CastShadow", CastShadow);
	UTEST_NOT_NULL("The mesh class has CustomDepthStencilValue", Stencil);
	const UClass* OwnerClass = CastShadow->GetOwnerClass();
	const TArray<FName> Observed = { TEXT("CastShadow"), TEXT("CustomDepthStencilValue") };

	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	const UE::EntityMetaData::Record::FComponentLevel* Defaults = UE::EntityMetaData::Record::GetDefaultsLevel(*MeshClass);
	UTEST_NOT_NULL("The mesh class's defaults level", Defaults);
	UTEST_TRUE("The mesh class has generated structs", Defaults->Payload.IsValid());
	const UScriptStruct* PayloadStruct = Defaults->Payload.GetScriptStruct();
	const FBoolProperty* CastShadowField = CastField<FBoolProperty>(PayloadStruct->FindPropertyByName(CastShadow->GetFName()));
	UTEST_NOT_NULL("The payload struct records CastShadow", CastShadowField);
	UTEST_TRUE("The payload struct records CastShadow and CustomDepthStencilValue", PayloadStruct->FindPropertyByName(Stencil->GetFName()) != nullptr);
	const bool bSaved = !CastShadowField->GetPropertyValue_InContainer(Defaults->Payload.GetMemory());

	// The level: CastShadow overridden to the opposite of its default
	UE::EntityMetaData::Record::FComponentLevel Level;
	Level.Header = Defaults->Header;
	Level.Payload = Defaults->Payload;
	CastShadowField->SetPropertyValue_InContainer(Level.Payload.GetMutableMemory(), bSaved);
	FOverriddenPropertyNode& PayloadRoot = Level.PayloadOverrides.GetRootOverriddenPropertyNode();
	PayloadRoot.SetOperation(EOverriddenPropertyOperation::Modified);
	Level.PayloadOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, PayloadRoot, FOverriddenPropertyNodeID(CastShadowField));
	UE::EntityMetaData::Record::FComponentLevel DefaultsCopy;
	DefaultsCopy.Header = Defaults->Header;
	DefaultsCopy.Payload = Defaults->Payload;
	// One record's tables for every block of bytes below, which the record at the end holds together
	UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables RecordTables;
	TArray<uint8> HeaderBytes;
	TArray<uint8> PayloadBytes;
	UTEST_TRUE("The level was saved", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*MeshClass, DefaultsCopy, Level, RecordTables.Tables, HeaderBytes, PayloadBytes));

	// The same value on an object, written by the class
	UObject* Saved = NewObject<UObject>(GetTransientPackage(), MeshClass, NAME_None, RF_Transient);
	ON_SCOPE_EXIT
	{
		Saved->MarkAsGarbage();
	};
	// Saved is made outside any entity: each of the three reads of Tagged, its bytes, below (LoadAsObject) leaves the non-nullable entity
	// reference of the object it reads into without a value, which the engine defaults to a new entity
	AddExpectedMessagePlain(TEXT("Failed to serialize value for non-nullable property"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
	CastShadow->SetPropertyValue_InContainer(Saved, bSaved);
	// Saved as the one override of the object, as the details panel records it: an object with overridable serialization saves only
	// its overridden properties
	{
		const FPropertyVisitorPath Path{ FPropertyVisitorInfo(CastShadow) };
		FOverridableManager::Get().PreOverrideProperty(Saved, Path, EPropertyChangeType::ValueSet);
		FOverridableManager::Get().PostOverrideProperty(Saved, Path, EPropertyChangeType::ValueSet);
	}
	TArray<uint8> Tagged;
	{
		FObjectWriter Writer(Tagged);
		FStructuredArchiveFromArchive StructuredWriter(Writer);
		MeshClass->SerializeTaggedProperties(StructuredWriter.GetSlot(), reinterpret_cast<uint8*>(Saved), MeshClass, reinterpret_cast<uint8*>(MeshClass->GetDefaultObject()));
	}

	auto Compare = [&](const TCHAR* Case, TArray<uint8>& LoadingBytes, TConstArrayView<uint8> MetaDataPayload)
	{
		const TArray<FString> Loading = LoadAsObject(*MeshClass, LoadingBytes, Observed);
		bool bResolved = false;
		const TArray<FString> Metadata = ResolveAsMetaData(*MeshClass, *Defaults, HeaderBytes, MetaDataPayload, RecordTables.Tables, Observed, bResolved);
		AddInfo(FString::Printf(TEXT("%s: loading CastShadow '%s', CustomDepthStencilValue '%s'; metadata '%s', '%s'."), Case, *Loading[0], *Loading[1], *Metadata[0], *Metadata[1]));
		TestTrue(FString::Printf(TEXT("%s: the level resolves"), Case), bResolved);
		TestEqual(FString::Printf(TEXT("%s: CastShadow holds what loading gives"), Case), Metadata[0], Loading[0]);
		TestEqual(FString::Printf(TEXT("%s: CustomDepthStencilValue holds what loading gives"), Case), Metadata[1], Loading[1]);
		return Loading;
	};

	// The saved order: the record's type holds the recorded properties in the class's property order, the order a package saves an
	// object's tags in, so tags naming one property reach it in the same order in both
	{
		TMap<FName, int32> ClassOrder;
		for (const FProperty* Property = MeshClass->PropertyLink; Property != nullptr; Property = Property->PropertyLinkNext)
		{
			ClassOrder.Add(Property->GetFName(), ClassOrder.Num());
		}
		int32 Previous = INDEX_NONE;
		int32 NumOrdered = 0;
		bool bInClassOrder = true;
		for (TFieldIterator<FProperty> It(PayloadStruct); It; ++It)
		{
			if (const int32* Position = ClassOrder.Find(It->GetFName()))
			{
				bInClassOrder = bInClassOrder && *Position > Previous;
				Previous = *Position;
				++NumOrdered;
			}
		}
		AddInfo(FString::Printf(TEXT("Saved order: %d recorded fields of the payload struct checked against the class's property order."), NumOrdered));
		TestTrue(TEXT("Saved order: the payload struct holds the recorded properties in the class's property order"), bInClassOrder && NumOrdered >= 2);
	}

	// Control: no redirect
	{
		RefreshMirroredPropertyRedirects();
		const TArray<FString> Loading = Compare(TEXT("No redirect"), Tagged, PayloadBytes);
		TestEqual(TEXT("No redirect: loading reads the saved CastShadow"), Loading[0], FString(bSaved ? TEXT("True") : TEXT("False")));
	}

	// A removed property: CastShadow redirected to a name no property has
	{
		FScopedRedirects Redirects({ MakePropertyRedirect(*OwnerClass, CastShadow->GetFName(), FName(TEXT("NoSuchPropertyForPropertyRedirectsTest"))) });
		const TArray<FString> Loading = Compare(TEXT("CastShadow redirected to no property"), Tagged, PayloadBytes);
		TestEqual(TEXT("CastShadow redirected to no property: loading drops the saved value"), Loading[0], FString(bSaved ? TEXT("False") : TEXT("True")));
	}

	// A renamed and retyped property: CastShadow redirected to CustomDepthStencilValue
	{
		FScopedRedirects Redirects({ MakePropertyRedirect(*OwnerClass, CastShadow->GetFName(), Stencil->GetFName()) });
		const TArray<FString> Loading = Compare(TEXT("CastShadow redirected to CustomDepthStencilValue"), Tagged, PayloadBytes);
		TestEqual(TEXT("CastShadow redirected to CustomDepthStencilValue: loading converts the saved bool into the int"), Loading[1], FString(bSaved ? TEXT("1") : TEXT("0")));
	}

	// A renamed property saved before the rename: an old name redirected to CastShadow
	{
		const FName OldName(TEXT("PropertyRedirectsTest_OldCastShadow"));
		const UScriptStruct* OldType = MakeGeneratedStruct(MakeGeneratedStructName(TEXT("Test"), TEXT("PropertyRedirectsOldName")), [&](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
		{
			OutFields.Add(CastFieldChecked<FProperty>(FField::Duplicate(CastShadowField, &InOwner, OldName)));
		});
		UTEST_NOT_NULL("The struct holding the old name was made", OldType);
		FInstancedStruct OldValue(OldType);
		CastFieldChecked<FBoolProperty>(OldType->FindPropertyByName(OldName))->SetPropertyValue_InContainer(OldValue.GetMutableMemory(), bSaved);

		// Written by a struct: preceded by the attribute a class writes first, so that a class reads it in step
		FInstancedStruct OldDefaults(OldType);
		CastFieldChecked<FBoolProperty>(OldType->FindPropertyByName(OldName))->SetPropertyValue_InContainer(OldDefaults.GetMutableMemory(), !bSaved);
		TArray<uint8> OldTagged;
		{
			FObjectWriter Writer(OldTagged);
			uint8 NoSerializationControlExtension = 0;
			Writer << NoSerializationControlExtension;
			FStructuredArchiveFromArchive StructuredWriter(Writer);
			OldType->SerializeTaggedProperties(StructuredWriter.GetSlot(), static_cast<uint8*>(OldValue.GetMutableMemory()), const_cast<UScriptStruct*>(OldType), static_cast<uint8*>(OldDefaults.GetMutableMemory()));
		}
		FOverriddenPropertySet OldOverrides;
		OldOverrides.GetRootOverriddenPropertyNode().SetOperation(EOverriddenPropertyOperation::Replace);
		TArray<uint8> OldPayload;
		UTEST_TRUE("The level holding the old name was written", EncodeStructDelta(*OldType, OldValue.GetMutableMemory(), OldDefaults.GetMemory(), OldOverrides, RecordTables.Tables, OldPayload));

		FScopedRedirects Redirects({ MakePropertyRedirect(*OwnerClass, OldName, CastShadow->GetFName()) });
		const TArray<FString> Loading = Compare(TEXT("Old name redirected to CastShadow"), OldTagged, OldPayload);
		TestEqual(TEXT("Old name redirected to CastShadow: loading reads the value saved under the old name"), Loading[0], FString(bSaved ? TEXT("True") : TEXT("False")));

		// CastShadow and the old name both saved, in either order, with different values: the later tag wins
		for (const bool bOwnNameFirst : { true, false })
		{
			const TCHAR* Case = bOwnNameFirst ? TEXT("Both names saved, own name first") : TEXT("Both names saved, old name first");
			const UScriptStruct* BothType = MakeGeneratedStruct(MakeGeneratedStructName(TEXT("Test"), bOwnNameFirst ? TEXT("PropertyRedirectsBothNamesOwnFirst") : TEXT("PropertyRedirectsBothNamesOldFirst")), [&](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
			{
				FProperty* Own = CastFieldChecked<FProperty>(FField::Duplicate(CastShadowField, &InOwner, CastShadowField->GetFName()));
				FProperty* Old = CastFieldChecked<FProperty>(FField::Duplicate(CastShadowField, &InOwner, OldName));
				OutFields.Add(bOwnNameFirst ? Own : Old);
				OutFields.Add(bOwnNameFirst ? Old : Own);
			});
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s: the struct holding both names was made"), Case), BothType);
			const FBoolProperty* BothOwn = CastFieldChecked<FBoolProperty>(BothType->FindPropertyByName(CastShadowField->GetFName()));
			const FBoolProperty* BothOld = CastFieldChecked<FBoolProperty>(BothType->FindPropertyByName(OldName));
			TestEqual(*FString::Printf(TEXT("%s: the struct holds the fields in the order asked"), Case), BothType->PropertyLink == BothOwn, bOwnNameFirst);
			// CastShadow saved as bSaved, the old name as the opposite; the defaults differ from both, so both tags are written
			FInstancedStruct BothValue(BothType);
			BothOwn->SetPropertyValue_InContainer(BothValue.GetMutableMemory(), bSaved);
			BothOld->SetPropertyValue_InContainer(BothValue.GetMutableMemory(), !bSaved);
			FInstancedStruct BothDefaults(BothType);
			BothOwn->SetPropertyValue_InContainer(BothDefaults.GetMutableMemory(), !bSaved);
			BothOld->SetPropertyValue_InContainer(BothDefaults.GetMutableMemory(), bSaved);
			TArray<uint8> BothTagged;
			{
				FObjectWriter Writer(BothTagged);
				uint8 NoSerializationControlExtension = 0;
				Writer << NoSerializationControlExtension;
				FStructuredArchiveFromArchive StructuredWriter(Writer);
				BothType->SerializeTaggedProperties(StructuredWriter.GetSlot(), static_cast<uint8*>(BothValue.GetMutableMemory()), const_cast<UScriptStruct*>(BothType), static_cast<uint8*>(BothDefaults.GetMutableMemory()));
			}
			FOverriddenPropertySet BothOverrides;
			BothOverrides.GetRootOverriddenPropertyNode().SetOperation(EOverriddenPropertyOperation::Replace);
			TArray<uint8> BothPayload;
			UTEST_TRUE(*FString::Printf(TEXT("%s: the level holding both names was written"), Case), EncodeStructDelta(*BothType, BothValue.GetMutableMemory(), BothDefaults.GetMemory(), BothOverrides, RecordTables.Tables, BothPayload));
			const TArray<FString> BothLoading = Compare(Case, BothTagged, BothPayload);
			// Canary of the traced rule: the later tag's value
			const bool bLaterValue = bOwnNameFirst ? !bSaved : bSaved;
			TestEqual(*FString::Printf(TEXT("%s: loading keeps the later saved tag's value"), Case), BothLoading[0], FString(bLaterValue ? TEXT("True") : TEXT("False")));
		}

		// With a class redirect too: a record whose component names the class by an old path (the class renamed since), resolved as
		// composing resolves it (ComposeEntityRecordLevel). The class redirect gives the class, whose property redirects then apply.
		const FString OldClassPath = TEXT("/Game/PropertyRedirectsTest/OldMeshPackage.OldMeshClassForPropertyRedirectsTest");
		FScopedRedirects ClassRedirect({ FCoreRedirect(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(OldClassPath), FCoreRedirectObjectName(MeshClass->GetPathName())) });
		const FName ComponentName(TEXT("PropertyRedirectsTest_Mesh"));
		FEntityMetaDataSavedComponentLevelMap Components;
		FEntityMetaDataSavedComponentLevel& Entry = Components.Components.Add(ComponentName);
		Entry.Header = HeaderBytes;
		Entry.Payload = OldPayload;
		FEntityMetaDataSavedComponentLevelMap Inherited;
		FOverriddenPropertySet MapOverrides;
		FOverriddenPropertyNode& MapRoot = MapOverrides.GetRootOverriddenPropertyNode();
		MapRoot.SetOperation(EOverriddenPropertyOperation::Modified);
		const FMapProperty* MapProperty = CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentLevelMap::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentLevelMap, Components)));
		FOverriddenPropertyNode* MapNode = MapOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, MapRoot, FOverriddenPropertyNodeID(MapProperty));
		MapOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Add, *MapNode, FOverriddenPropertyNodeID::FromMapKey(MapProperty->KeyProp, &ComponentName));
		FEntityMetaDataSavedRecord LevelRecord;
		UTEST_TRUE("The record's components were written", EncodeStructDelta(*FEntityMetaDataSavedComponentLevelMap::StaticStruct(), &Components, &Inherited, MapOverrides, RecordTables.Tables, LevelRecord.ComponentsDelta.Bytes));
		LevelRecord.NameTable = RecordTables.NameTable;
		LevelRecord.AssetPathTable = RecordTables.AssetPathTable;
		// The component's class as the package's export table names it: the class's import, under its old path
		LevelRecord.Decoded.ExportClasses.Emplace().ClassesByExportKey.Add(ComponentName.ToString(), FSoftClassPath(OldClassPath));
		FEntityMetaDataComposedRecord Composed;
		TestTrue(TEXT("Class and property redirects: the record composes"), UE::EntityMetaData::Compose::ComposeEntityRecordLevel(nullptr, LevelRecord, Composed));
		const FEntityMetaDataComposedComponent* Component = Composed.Components.Find(ComponentName);
		const FProperty* Field = nullptr;
		const void* Value = Component != nullptr ? Component->FindPayloadValue(TEXT("CastShadow"), &Field) : nullptr;
		FString MetaDataText;
		if (Value != nullptr && Field != nullptr)
		{
			Field->ExportTextItem_Direct(MetaDataText, Value, nullptr, nullptr, PPF_None);
		}
		AddInfo(FString::Printf(TEXT("Class and property redirects: the component resolves as '%s', CastShadow '%s'; loading '%s'."), Component != nullptr ? *Component->ClassPath.ToString() : TEXT("<none>"), *MetaDataText, *Loading[0]));
		TestEqual(TEXT("Class and property redirects: the component is of the redirected class"), Component != nullptr ? Component->ClassPath.ToString() : FString(), MeshClass->GetPathName());
		TestEqual(TEXT("Class and property redirects: CastShadow holds what loading gives"), MetaDataText, Loading[0]);

		// A package redirect instead (the class's package renamed since): the linker follows package redirects for an import's class
		// (FLinkerLoad::FixupImportMap), and so does FCoreRedirects::GetRedirectedName for a class path (it also looks package redirects up)
		const FString OldPackage = TEXT("/Game/PropertyRedirectsTest/OldMeshPackageOnly");
		FScopedRedirects PackageRedirect({ FCoreRedirect(ECoreRedirectFlags::Type_Package, FCoreRedirectObjectName(NAME_None, NAME_None, FName(*OldPackage)), FCoreRedirectObjectName(NAME_None, NAME_None, MeshClass->GetOutermost()->GetFName())) });
		const FString ClassInOldPackage = OldPackage + TEXT(".") + MeshClass->GetName();
		LevelRecord.ComponentsDelta.Reset();
		UTEST_TRUE("The record's components were written with the class in its old package", EncodeStructDelta(*FEntityMetaDataSavedComponentLevelMap::StaticStruct(), &Components, &Inherited, MapOverrides, RecordTables.Tables, LevelRecord.ComponentsDelta.Bytes));
		LevelRecord.NameTable = RecordTables.NameTable;
		LevelRecord.AssetPathTable = RecordTables.AssetPathTable;
		LevelRecord.Decoded.ExportClasses->ClassesByExportKey.Add(ComponentName.ToString(), FSoftClassPath(ClassInOldPackage));
		FEntityMetaDataComposedRecord ComposedFromOldPackage;
		TestTrue(TEXT("Package redirect: the record composes"), UE::EntityMetaData::Compose::ComposeEntityRecordLevel(nullptr, LevelRecord, ComposedFromOldPackage));
		const FEntityMetaDataComposedComponent* FromOldPackage = ComposedFromOldPackage.Components.Find(ComponentName);
		AddInfo(FString::Printf(TEXT("Package redirect: the component resolves as '%s'."), FromOldPackage != nullptr ? *FromOldPackage->ClassPath.ToString() : TEXT("<none>")));
		TestEqual(TEXT("Package redirect: the component is of the class in its new package"), FromOldPackage != nullptr ? FromOldPackage->ClassPath.ToString() : FString(), MeshClass->GetPathName());
	}
	return true;
}

/**
 * The one property redirect loading may not apply that the metadata always applies: a redirect whose old name is still a saved
 * property of the class. Loading looks a saved name up among the redirects only when it is not the property it expects next in its
 * class's order (UStruct::SerializeVersionedTaggedProperties), so such a redirect is skipped when that property is saved right after
 * the previous saved one, which depends on properties the metadata does not record. No such redirect may exist for the classes the
 * metadata records: every class with record rules and every material class (their slots' subobjects), with their supers, checked
 * against every property redirect registered (ini and code alike: FCoreRedirects holds them all).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataPropertyRedirectSourcesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.PropertyRedirectSources", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataPropertyRedirectSourcesTest::RunTest(const FString& Parameters)
{
	using UE::EntityMetaData::Tests::PropertyRedirects::RedirectSource;

	TArray<const UClass*> RuleClasses = UE::EntityMetaData::Rules::GetComponentRecordRulesClasses();
	RuleClasses.Add(verse::material::StaticClass());

	int32 NumClasses = 0;
	int32 NumProperties = 0;
	auto FindSources = [&RuleClasses, &NumClasses, &NumProperties]()
	{
	TSet<const UStruct*> Checked;
	NumClasses = 0;
	NumProperties = 0;
	TArray<FString> Sources;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		if (It->HasAnyClassFlags(CLASS_NewerVersionExists) || !RuleClasses.ContainsByPredicate([&It](const UClass* RuleClass) { return It->IsChildOf(RuleClass); }))
		{
			continue;
		}
		++NumClasses;
		for (const UStruct* Struct = *It; Struct != nullptr; Struct = Struct->GetSuperStruct())
		{
			bool bAlreadyChecked = false;
			Checked.Add(Struct, &bAlreadyChecked);
			if (bAlreadyChecked)
			{
				continue;
			}
			const UPackage* Package = Struct->GetOutermost();
			const FName OuterName = Package == Struct->GetOuter() ? Struct->GetFName() : FName(Struct->GetPathName(Package));
			for (TFieldIterator<FProperty> PropertyIt(Struct, EFieldIterationFlags::None); PropertyIt; ++PropertyIt)
			{
				if (PropertyIt->HasAnyPropertyFlags(CPF_Transient | CPF_SkipSerialization))
				{
					continue;
				}
				++NumProperties;
				const FCoreRedirectObjectName Name(PropertyIt->GetFName(), OuterName, Package->GetFName());
				const FCoreRedirectObjectName Redirected = FCoreRedirects::GetRedirectedName(ECoreRedirectFlags::Type_Property, Name);
				if (Redirected != Name)
				{
					Sources.Add(FString::Printf(TEXT("%s -> %s"), *Name.ToString(), *Redirected.ToString()));
				}
			}
		}
	}
	return Sources;
	};

	// Control: a redirect from a saved property of a recorded class is found
	{
		const FProperty* CastShadow = UE::EntityMetaData::Rules::FindPropertyByVerseName(*verse::mesh_component::StaticClass(), TEXT("CastShadow"));
		UTEST_NOT_NULL("mesh_component has CastShadow", CastShadow);
		const UClass* OwnerClass = CastShadow->GetOwnerClass();
		const TArray<FCoreRedirect> Control = { UE::EntityMetaData::Tests::PropertyRedirects::MakePropertyRedirect(*OwnerClass, CastShadow->GetFName(), FName(TEXT("NoSuchPropertyForPropertyRedirectSourcesTest"))) };
		FCoreRedirects::AddRedirectList(Control, RedirectSource);
		const TArray<FString> ControlSources = FindSources();
		FCoreRedirects::RemoveRedirectList(Control, RedirectSource);
		TestTrue(TEXT("Control: a redirect registered from CastShadow is found"), ControlSources.ContainsByPredicate([](const FString& Source) { return Source.Contains(TEXT("NoSuchPropertyForPropertyRedirectSourcesTest")); }));
	}

	const TArray<FString> Sources = FindSources();
	AddInfo(FString::Printf(TEXT("Checked %d recorded classes, %d saved properties of them and their supers, against every property redirect."), NumClasses, NumProperties));
	TestTrue(TEXT("Some recorded class was found"), NumClasses > 0);
	for (const FString& Source : Sources)
	{
		AddError(FString::Printf(TEXT("A property redirect's old name is still a saved property of a recorded class, which loading may skip and the metadata applies: %s"), *Source));
	}
	return true;
}

/*
 * Transform overrides are per member of the local transform: placing an instance with the placement factory's parameters overrides its
 * Translation only (LocalTransformInternal Modified, Translation Replace), and the gizmo as the editor drives it (SetGlobalTransformOnComponent
 * of the changed elements, interactive, then NotifyTransformEditComplete) overrides Translation, Rotation and Scale, whatever changed. An
 * edit of the prefab's Rotation and Scale saved after the map therefore reaches the first instance and not the second, and the metadata
 * must say the same as loading.
 */
namespace UE::EntityMetaData::Tests::TransformOverrides
{

using namespace UE::EntityMetaData;

static verse::transform_component* FindTransform(const verse::entity& InEntity)
{
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		if (verse::transform_component* Transform = Cast<verse::transform_component>(Component.Get()))
		{
			return Transform;
		}
	}
	return nullptr;
}

static verse::entity* LevelRootOf(UWorld* InWorld)
{
	return ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel)->GetLevelEntity();
}

/** Saves the given package and every dirty package under the run's folder (external entity packages), nothing else. */
static bool SaveRunPackages(UPackage* InMain, const FString& InFolder)
{
	TArray<UPackage*> Packages = { InMain };
	for (TObjectIterator<UPackage> It; It; ++It)
	{
		if (*It != InMain && It->IsDirty() && It->GetName().StartsWith(InFolder + TEXT("/")))
		{
			Packages.Add(*It);
		}
	}
	return UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ false);
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

/**
 * The gizmo's call (UEntityElementWorldInterface::GizmoManipulationDeltaUpdate): the changed elements, interactive, then the edit-complete
 * notification.
 */
static void GizmoEdit(const FTransform& InNewLocal, ETransformElements InElements, verse::transform_component& InOutTransform)
{
	// Global = Local * Dependent, so the dependent transform is Local^-1 * Global
	const FTransform Dependent = InOutTransform.GetLocalFTransform().Inverse() * InOutTransform.GetGlobalFTransform();
	UE::SceneGraphAPI::SetGlobalTransformOnComponent(&InOutTransform, InNewLocal * Dependent, InElements, /*bInteractive*/ true);
	UE::SceneGraphAPI::NotifyTransformEditComplete(&InOutTransform);
}

struct FTransformCase
{
	const TCHAR* Name = nullptr;
	FSoftObjectPath Path;
	bool bFound = false;
	Read::FReadResult Local;
	FTransform MetaDataLocal;
	Read::FReadResult World;
	FTransform MetaDataWorld;
	FTransform LoadedLocal;
	FTransform LoadedWorld;
};

static FString Describe(const FTransform& InTransform)
{
	return FString::Printf(TEXT("T(%.2f %.2f %.2f) R(%s) S(%.2f %.2f %.2f)"), InTransform.GetTranslation().X, InTransform.GetTranslation().Y, InTransform.GetTranslation().Z, *InTransform.Rotator().ToString(), InTransform.GetScale3D().X, InTransform.GetScale3D().Y, InTransform.GetScale3D().Z);
}

} // namespace UE::EntityMetaData::Tests::TransformOverrides

/**
 * Transform readers against loading, in two sub-checks on one map, saved once, read from its file without loading it, then loaded:
 *
 * Parity.TransformOverrides.PerMember: per-member transform overrides against loading. A prefab P (a root with a transform), and in the
 * map two instances of it: TO_I_Placed, placed with the placement factory's parameters (the drop transform, Translation only), and
 * TO_I_Gizmo, placed the same way then moved by the gizmo (Translation, Rotation and Scale overridden). The map is saved, then P's root
 * changes Rotation and Scale and P is saved again. Read from the map's file without loading it, each instance's local and world transform
 * equal loading's: TO_I_Placed takes P's new Rotation and Scale, TO_I_Gizmo keeps its own (both checked on the loaded side, so the case
 * cannot pass by accident).
 *
 * Parity.TransformOverrides.NonUniformScaleChain: a world transform across a non-uniform scale against loading: in the map, NU_A (yaw 45,
 * scale 3 x 1 x 1) holds NU_B (pitch 30, translation 10 x 5 x 0, scale 1 x 2 x 1), which holds NU_C (roll 20, translation 5 x 0 x 3). Read
 * from the map's file, NU_C's world transform equals NU_C's once the map is loaded again from that file: the local transforms composed
 * parent first, Local * ParentWorld (BuildWorldTransform), as the live entity, logged too, composes them. Composed child first instead, the
 * value differs (an FTransform cannot hold the shear of a rotated child under a non-uniform scale), which the test checks too, so that the
 * case tells the two orders apart. NU_A, NU_B and NU_C are plain entities: P's change after the map's save does not reach them.
 *
 * Every event a sub-check adds has the sub-check's name for its context. A sub-check that stops at a failed condition runs none of its
 * later steps; the other one goes on. The steps both share (the map, its save, its read and its load) end the test when they fail.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataTransformOverridesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.TransformOverrides", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataTransformOverridesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::TransformOverrides;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("TransformOverrides"));
	const FString Folder = TestContent.GetPackagePath();
	const FString RunId = TestContent.GetRunId();

	const TCHAR* const PerMember = TEXT("Parity.TransformOverrides.PerMember");
	const TCHAR* const NonUniformScaleChain = TEXT("Parity.TransformOverrides.NonUniformScaleChain");
	bool bPerMemberRuns = true;
	bool bNonUniformScaleChainRuns = true;
	// Runs one step of the sub-check InSubCheck with its name for context, unless an earlier step of it stopped at a failed condition
	const auto RunStep = [this](const TCHAR* InSubCheck, bool& bInOutRuns, TFunctionRef<bool()> InStep)
	{
		if (!bInOutRuns)
		{
			return;
		}
		PushContext(InSubCheck);
		bInOutRuns = InStep();
		PopContext();
		if (!bInOutRuns)
		{
			AddInfo(FString::Printf(TEXT("[%s] stopped at a failed condition: its later steps do not run."), InSubCheck));
		}
	};

	const FString MapPath = Folder / FString::Printf(TEXT("TO_Map_%s"), *RunId);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();

	UEntityPrefab* Prefab = nullptr;
	FTransformCase Cases[] = { { TEXT("TO_I_Placed") }, { TEXT("TO_I_Gizmo") } };
	RunStep(PerMember, bPerMemberRuns, [&]() -> bool
	{
		// P, made from an in-level entity, which becomes an instance of it
		verse::entity* Root = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRootOf(World)).SetEntityName(TEXT("TO_Created")).SetInitialTransform(FTransform(FVector(10.0, 0.0, 0.0))));
		UTEST_NOT_NULL("Entity created", Root);
		const FString PrefabName = FString::Printf(TEXT("TO_P_%s"), *RunId);
		Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(*PrefabName, Folder / PrefabName);
		UTEST_NOT_NULL("Prefab created", Prefab);
		UTEST_NOT_NULL("Prefab made from the entity", UE::SceneGraphUtil::CreatePrefabFromEntity(Root, Prefab));
		UTEST_TRUE("Prefab saved", SavePrefab(*Prefab));

		// The two instances
		World = GEditor->GetEditorWorldContext().World();
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Cases); ++Index)
		{
			FTransformCase& Case = Cases[Index];
			UE::SceneGraphUtil::FCreateEntityParams Params(LevelRootOf(World), TSubclassOf<verse::entity>(Prefab->GeneratedClass));
			// The placement factory's parameters (EntityPlacementFactory.cpp): the drop transform, translation only
			Params.SetEntityName(Case.Name).SetInitialTransform(FTransform(FVector(500.0, 200.0, 0.0))).SetTransformedElements(ETransformElements::Translation);
			verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(Params);
			verse::transform_component* Transform = Instance != nullptr ? FindTransform(*Instance) : nullptr;
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s placed, with a transform"), Case.Name), Transform);
			if (Index == 1)
			{
				FTransform Moved = Transform->GetLocalFTransform();
				Moved.AddToTranslation(FVector(0.0, 0.0, 50.0));
				GizmoEdit(Moved, ETransformElements::Translation, *Transform);
			}
			Case.Path = FSoftObjectPath(Instance);
		}
		return true;
	});

	const FTransform LocalA(FRotator(0.0, 45.0, 0.0), FVector::ZeroVector, FVector(3.0, 1.0, 1.0));
	const FTransform LocalB(FRotator(30.0, 0.0, 0.0), FVector(10.0, 5.0, 0.0), FVector(1.0, 2.0, 1.0));
	const FTransform LocalC(FRotator(0.0, 0.0, 20.0), FVector(5.0, 0.0, 3.0), FVector::OneVector);
	verse::entity* C = nullptr;
	RunStep(NonUniformScaleChain, bNonUniformScaleChainRuns, [&]() -> bool
	{
		World = GEditor->GetEditorWorldContext().World();
		verse::entity* A = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRootOf(World)).SetEntityName(TEXT("NU_A")).SetInitialTransform(LocalA));
		UTEST_NOT_NULL("NU_A created", A);
		verse::entity* B = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(A).SetEntityName(TEXT("NU_B")).SetInitialTransform(LocalB));
		UTEST_NOT_NULL("NU_B created", B);
		C = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(B).SetEntityName(TEXT("NU_C")).SetInitialTransform(LocalC));
		UTEST_NOT_NULL("NU_C created", C);
		return true;
	});
	UTEST_TRUE("Map saved", SaveRunPackages(World->GetPackage(), Folder));

	FTransform LiveWorld;
	FSoftObjectPath CPath;
	RunStep(NonUniformScaleChain, bNonUniformScaleChainRuns, [&]() -> bool
	{
		const verse::transform_component* LiveTransform = FindTransform(*C);
		UTEST_NOT_NULL("NU_C's transform", LiveTransform);
		LiveWorld = LiveTransform->GetGlobalFTransform();
		CPath = FSoftObjectPath(C);
		return true;
	});

	// P's root changes Rotation and Scale, saved after the map
	const FQuat NewRotation = FRotator(0.0, 30.0, 0.0).Quaternion();
	const FVector NewScale(2.0, 2.0, 2.0);
	RunStep(PerMember, bPerMemberRuns, [&]() -> bool
	{
		verse::entity* Template = Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());
		verse::transform_component* TemplateTransform = Template != nullptr ? FindTransform(*Template) : nullptr;
		UTEST_NOT_NULL("Prefab root transform", TemplateTransform);
		FTransform Edited = TemplateTransform->GetLocalFTransform();
		Edited.SetRotation(NewRotation);
		Edited.SetScale3D(NewScale);
		UE::SceneGraphAPI::SetLocalTransformOnComponent(TemplateTransform, Edited, ETransformElements::Rotation | ETransformElements::Scale, /*bInteractive*/ false);
		UTEST_TRUE("Prefab saved again", SavePrefab(*Prefab));
		return true;
	});

	// The metadata, the map not loaded
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	FTransform MetaDataWorld;
	Read::FReadResult World3;
	{
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		UTEST_TRUE("The map's metadata is read", ScanPackageMetaData(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), FName(*MapPath), Options, Store));
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		RunStep(PerMember, bPerMemberRuns, [&]() -> bool
		{
			Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32)
			{
				const FSoftObjectPath Path = Tree->GetPath(Entity);
				for (FTransformCase& Case : Cases)
				{
					if (Case.Path == Path)
					{
						Case.bFound = true;
						FEntityMetaDataTransformComponentValues Local;
						Case.Local = Read::ReadComponentValues(*Tree, Entity, Local);
						Case.MetaDataLocal = Local.LocalTransform;
						Case.World = Read::BuildWorldTransform(*Tree, Entity, Case.MetaDataWorld);
					}
				}
			});
			return true;
		});
		RunStep(NonUniformScaleChain, bNonUniformScaleChainRuns, [&]() -> bool
		{
			const FEntityMetaDataId CId = Store.FindEntity(CPath);
			UTEST_TRUE("NU_C is in the map's metadata", CId.IsSet());
			World3 = Read::BuildWorldTransform(*Tree, Tree->FindByStoreEntity(CId), MetaDataWorld);
			return true;
		});
	}

	// Loading: the map read again from its file
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	UTEST_NOT_NULL("Map loaded", World);
	RunStep(PerMember, bPerMemberRuns, [&]() -> bool
	{
		for (FTransformCase& Case : Cases)
		{
			const verse::entity* Loaded = Cast<verse::entity>(Case.Path.ResolveObject());
			const verse::transform_component* Transform = Loaded != nullptr ? FindTransform(*Loaded) : nullptr;
			if (!TestNotNull(*FString::Printf(TEXT("%s loaded, with a transform"), Case.Name), Transform))
			{
				continue;
			}
			Case.LoadedLocal = Transform->GetLocalFTransform();
			Case.LoadedWorld = Transform->GetGlobalFTransform();
		}

		for (const FTransformCase& Case : Cases)
		{
			AddInfo(FString::Printf(TEXT("%s: loading local %s world %s; metadata local %s (%s) world %s (%s, issues %s)."), Case.Name, *Describe(Case.LoadedLocal), *Describe(Case.LoadedWorld), *Describe(Case.MetaDataLocal), LexToString(Case.Local.Status), *Describe(Case.MetaDataWorld), LexToString(Case.World.Status), *LexToString(Case.World.Issues)));
			if (!TestTrue(*FString::Printf(TEXT("%s: in the metadata"), Case.Name), Case.bFound))
			{
				continue;
			}
			TestTrue(*FString::Printf(TEXT("%s: the local transform reads Valid"), Case.Name), Case.Local.Status == Read::EReadStatus::Valid);
			TestTrue(*FString::Printf(TEXT("%s: the local transform is the loaded one"), Case.Name), Case.MetaDataLocal.Equals(Case.LoadedLocal, UE_KINDA_SMALL_NUMBER));
			TestTrue(*FString::Printf(TEXT("%s: the world transform reads Valid"), Case.Name), Case.World.Status == Read::EReadStatus::Valid);
			TestTrue(*FString::Printf(TEXT("%s: the world transform is the loaded one"), Case.Name), Case.MetaDataWorld.Equals(Case.LoadedWorld, UE_KINDA_SMALL_NUMBER));
		}
		TestTrue(TEXT("Loading: the placed instance takes the prefab's new scale"), Cases[0].LoadedLocal.GetScale3D().Equals(NewScale, UE_KINDA_SMALL_NUMBER));
		TestTrue(TEXT("Loading: the placed instance takes the prefab's new rotation"), Cases[0].LoadedLocal.GetRotation().Equals(NewRotation, UE_KINDA_SMALL_NUMBER));
		TestTrue(TEXT("Loading: the instance moved by the gizmo keeps its own scale"), Cases[1].LoadedLocal.GetScale3D().Equals(FVector::OneVector, UE_KINDA_SMALL_NUMBER));
		TestTrue(TEXT("Loading: the instance moved by the gizmo keeps its own rotation"), Cases[1].LoadedLocal.GetRotation().Equals(FQuat::Identity, UE_KINDA_SMALL_NUMBER));
		return true;
	});
	RunStep(NonUniformScaleChain, bNonUniformScaleChainRuns, [&]() -> bool
	{
		const verse::entity* LoadedC = Cast<verse::entity>(CPath.ResolveObject());
		UTEST_TRUE("NU_C is the entity loaded from the map's file", LoadedC != nullptr && LoadedC->GetLinker() != nullptr);
		const verse::transform_component* LoadedTransform = LoadedC != nullptr ? FindTransform(*LoadedC) : nullptr;
		UTEST_NOT_NULL("NU_C loaded, with a transform", LoadedTransform);
		const FTransform LoadedWorld = LoadedTransform->GetGlobalFTransform();
		AddInfo(FString::Printf(TEXT("NU_C world: loaded %s, live before the load %s, metadata %s (%s)"), *LoadedWorld.ToString(), *LiveWorld.ToString(), *MetaDataWorld.ToString(), LexToString(World3.Status)));
		TestTrue(TEXT("NU_C's world transform from metadata is Valid"), World3.Status == Read::EReadStatus::Valid);
		TestTrue(TEXT("NU_C's world transform from metadata is the loaded one"), MetaDataWorld.Equals(LoadedWorld, 1.e-3));
		const FTransform ChildFirst = (LocalC * LocalB) * LocalA;
		TestFalse(TEXT("Composed child first, the value differs: the case tells the two orders apart"), ChildFirst.Equals(LoadedWorld, 1.e-3));
		return true;
	});
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
