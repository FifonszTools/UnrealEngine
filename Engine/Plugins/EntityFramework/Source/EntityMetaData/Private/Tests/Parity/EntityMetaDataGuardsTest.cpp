// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "AssetRegistry/PackageReader.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "Tests/EntityMetaDataGeneratedTestTypes.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "EntityMetaDataPackageScan.h"
#include "Read/EntityMetaDataResolve.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Rules/EntityMetaDataPayloadMapping.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Read/EntityMetaDataResolvedEntityTreePrivate.h"
#include "EntityMetaDataStore.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "Tests/Read/EntityMetaDataToolReaders.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "Compose/EntityMetaDataCompose.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MeshEntityComponent.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Origin.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "UObject/CoreRedirects.h"
#include "UObject/Linker.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/Package.h"
#include "UObject/PackageStructuredMetadataFormat.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectHash.h"
#include "SceneGraphUtil.h"
#include "TransformEntityComponent.h"

/*
 * Runtime guards of the readers, the scan, the store and the tests' own saving.
 *
 * Two of the guards protect the readers from a layout they cannot trust:
 * - a payload mapping that no longer fits the struct it fills (the visualization fragment FEntityMetaDataMeshComponentValues, which the engine owns);
 * - record rules selecting what a record cannot hold (a hard reference to an object that is not a subobject).
 *
 * Both make the readers concerned return Unavailable, instead of values a field may have kept at its seed. Why the logging differs: the
 * mapping that no longer fits logs an Error once per mapping, while refused record rules log at Log level only (editor code runs for UEFN
 * creators).
 */
namespace UE::EntityMetaData::Tests::Guards
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using namespace UE::EntityMetaData;
using UE::EntityMetaData::Tests::Utils::ScanAndComposeMap;

/** What the readers give for one entity of a store. */
struct FReads
{
	UE::EntityMetaData::Read::FReadResult Visualization;
	FString VisualizationOutput;
	UE::EntityMetaData::Read::FReadResult MeshPath;
	UE::EntityMetaData::Read::FReadResult Materials;
	UE::EntityMetaData::Read::FReadResult LocalTransform;
	UE::EntityMetaData::Read::FReadResult MeshClass;
	bool bRawVisualization = false;
	bool bFound = false;
};

static FString VisualizationText(const FEntityMetaDataMeshComponentValues& InFragment)
{
	FString Text;
	FEntityMetaDataMeshComponentValues::StaticStruct()->ExportText(Text, &InFragment, nullptr, nullptr, PPF_None, nullptr);
	return Text;
}

/** A saved map holding one entity with a mesh component (a sort priority set) and a transform component, the map no longer open. */
struct FGuardContent
{
	FString MapPath;
	FSoftObjectPath EntityPath;
};

static bool MakeContent(FAutomationTestBase& InTest, const FString& InFolder, FGuardContent& Out, const UClass* InMeshClass = nullptr)
{
	Out.MapPath = InFolder / FString::Printf(TEXT("Guards_Map_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPath)))
	{
		return false;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(TEXT("Guards_Entity")));
	const UClass* ComponentClass = InMeshClass != nullptr ? InMeshClass : verse::mesh_component::StaticClass();
	verse::mesh_component* Mesh = Entity != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, TSubclassOf<verse::component>(const_cast<UClass*>(ComponentClass)))) : nullptr;
	if (!InTest.TestNotNull(TEXT("Entity with a mesh placed"), Mesh))
	{
		return false;
	}
	SetInt64("TranslucencySortPriority", 6, *Mesh);
	if (FindComponent<verse::transform_component>(*Entity) == nullptr)
	{
		UE::SceneGraphAPI::CreateComponent(Entity, verse::transform_component::StaticClass());
	}
	if (verse::transform_component* Transform = FindComponent<verse::transform_component>(*Entity))
	{
		SetLocalTranslation(FVector(1.0, 2.0, 3.0), *Transform);
	}
	Out.EntityPath = FSoftObjectPath(Entity);
	if (!InTest.TestTrue(TEXT("Map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPath)))
	{
		return false;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/** The readers of the entity at InEntityPath in a composed store. */
static FReads ReadFromStore(const FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, const FSoftObjectPath& InEntityPath)
{
	FReads Reads;
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(InStore, InClassMetaData);
	Tree->ForEachDepthFirst([&](UE::EntityMetaData::Read::FResolvedEntityId Entity, int32)
	{
		if (Tree->GetPath(Entity) != InEntityPath)
		{
			return;
		}
		Reads.bFound = true;
		FEntityMetaDataMeshComponentValues Fragment;
		Fragment.TranslucencySortPriority = 4321;
		Reads.Visualization = UE::EntityMetaData::Read::ReadComponentValues(*Tree, Entity, Fragment);
		Reads.VisualizationOutput = VisualizationText(Fragment);
		FSoftObjectPath MeshPath;
		Reads.MeshPath = UE::EntityMetaData::Read::GetMeshAssetPath(*Tree, Entity, MeshPath);
		TArray<TObjectPtr<UMaterialInterface>> Materials;
		Reads.Materials = UE::EntityMetaData::Tests::BuildMeshMaterialsForTools(*Tree, Entity, nullptr, Materials);
		FEntityMetaDataTransformComponentValues Local;
		Reads.LocalTransform = UE::EntityMetaData::Read::ReadComponentValues(*Tree, Entity, Local);
		FTopLevelAssetPath MeshClass;
		Reads.MeshClass = UE::EntityMetaData::Read::GetMeshComponentClass(*Tree, Entity, MeshClass);
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		if (const FEntityMetaDataComposedRecord* Record = UE::EntityMetaData::Read::FindComposedRecord(*Tree, Entity))
		{
			FEntityMetaDataMeshComponentValues Raw;
			Reads.bRawVisualization = UE::EntityMetaData::Read::BuildMeshComponentValues(*Record, Raw);
		}
	});
	return Reads;
}

/** The readers of the content's entity, from a fresh read of the map (composed now: after a rules change too). */
static FReads ReadGuardContent(const FGuardContent& InContent)
{
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	FEntityMetaDataStore Store;
	ScanAndComposeMap(InContent.MapPath, ClassMetaData, Store);
	return ReadFromStore(Store, ClassMetaData, InContent.EntityPath);
}

/** Whether the property of InClass named InName is a hard reference to an object that is not a subobject. */
static bool IsPlainHardReference(const UClass& InClass, FName InName)
{
	for (TFieldIterator<FObjectPropertyBase> Property(&InClass); Property; ++Property)
	{
		if (Property->GetFName() == InName)
		{
			return CastField<FSoftObjectProperty>(*Property) == nullptr && Property->ArrayDim == 1 && !UE::EntityMetaData::Generated::IsSubObjectField(InClass, **Property) && !UE::EntityMetaData::Generated::IsSubObjectArrayField(InClass, **Property);
		}
	}
	return false;
}

static constexpr int64 InstanceSortPriority = 7;
static constexpr int64 SiblingSortPriority = 6;

/**
 * A saved map holding an instance of the truck prefab overriding its mesh's sort priority (or overriding nothing, see MakeInstanceContent),
 * and a plain entity with a mesh of its own.
 */
struct FInstanceContent
{
	FString MapPath;
	FSoftObjectPath InstancePath;
	FSoftObjectPath SiblingPath;
};

/**
 * Makes the instance content under InFolder, with an instance of InPrefab (the test's truck prefab, MakeTruckPrefab: a mesh component at its
 * root and a template child), and closes the map. InBeforeSave runs once the entities exist, before the map is saved (null: nothing). With
 * bInOverrideInstance false the instance keeps its prefab's values: its components are inherited and untouched. False when it could not be
 * made.
 */
static bool MakeInstanceContent(FAutomationTestBase& InTest, const FString& InFolder, const UEntityPrefab& InPrefab, FInstanceContent& Out, TFunction<void()> InBeforeSave = nullptr, bool bInOverrideInstance = true)
{
	if (!InTest.TestNotNull(TEXT("The truck prefab has a generated class"), InPrefab.GeneratedClass.Get()))
	{
		return false;
	}
	Out.MapPath = InFolder / FString::Printf(TEXT("Guards_Instance_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPath)))
	{
		return false;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(InPrefab.GeneratedClass)).SetEntityName(TEXT("Guards_Instance")));
	verse::mesh_component* InstanceMesh = Instance != nullptr ? FindComponent<verse::mesh_component>(*Instance) : nullptr;
	verse::entity* Sibling = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(TEXT("Guards_Sibling")));
	verse::mesh_component* SiblingMesh = Sibling != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Sibling, verse::mesh_component::StaticClass())) : nullptr;
	if (!InTest.TestNotNull(TEXT("Instance with a mesh placed"), InstanceMesh) || !InTest.TestNotNull(TEXT("Sibling with a mesh placed"), SiblingMesh))
	{
		return false;
	}
	if (bInOverrideInstance)
	{
		SetInt64("TranslucencySortPriority", InstanceSortPriority, *InstanceMesh);
	}
	SetInt64("TranslucencySortPriority", SiblingSortPriority, *SiblingMesh);
	Out.InstancePath = FSoftObjectPath(Instance);
	Out.SiblingPath = FSoftObjectPath(Sibling);
	if (InBeforeSave)
	{
		InBeforeSave();
	}
	if (!InTest.TestTrue(TEXT("Map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPath)))
	{
		return false;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	return true;
}

/** Overwrites, in the package file, every byte of the payload of InStruct the entity at InEntityPath contributed. False when there is none. */
static bool DamagePayload(const FString& InFilename, FName InPackageName, const FSoftObjectPath& InEntityPath, const UScriptStruct& InStruct)
{
	int64 Start = INDEX_NONE;
	int32 Size = 0;
	{
		FPackageReader Reader;
		if (!Reader.OpenPackageFile(InFilename))
		{
			return false;
		}
		UE::PackageStructuredMetadata::FIndex Index;
		if (!UE::PackageStructuredMetadata::ReadIndex(Reader, Reader.GetPackageFileSummary(), Reader.GetOffsetTable(), Index) || !(Reader.GetNamesView(Index.Names) && Reader.GetImportsView(Index.ImportMap) && Reader.GetExportsView(Index.ExportMap) && Reader.GetSoftObjectPathsView(Index.SoftObjectPaths)))
		{
			return false;
		}
		Index.PackageName = InPackageName;
		for (const UE::PackageStructuredMetadata::FEntry& Entry : Index.Entries)
		{
			if (Index.GetObjectPathName(Entry.ObjectIndex) == InEntityPath.ToString() && Index.GetStructPath(Entry) == InStruct.GetPathName())
			{
				Start = Index.BlobStart + Entry.PayloadOffset;
				Size = Entry.PayloadSize;
			}
		}
	}
	TArray<uint8> Bytes;
	if (Start == INDEX_NONE || Size <= 0 || !FFileHelper::LoadFileToArray(Bytes, *InFilename) || Start + Size > Bytes.Num())
	{
		return false;
	}
	FMemory::Memset(Bytes.GetData() + Start, 0xFF, Size);
	return FFileHelper::SaveArrayToFile(Bytes, *InFilename);
}

/** The world and local transform readers of one entity, and what loading gives it. */
struct FOriginCase
{
	const TCHAR* Name = nullptr;
	FSoftObjectPath Path;
	bool bFound = false;
	UE::EntityMetaData::Read::FReadResult World;
	FTransform WorldOutput;
	UE::EntityMetaData::Read::FReadResult Local;
	bool bLoadedHasOrigin = false;
	FTransform LoadedWorld;
};

static verse::entity* CreateOriginTestEntity(const TCHAR* InName, const FVector& InTranslation, verse::entity& InOutParent)
{
	verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(&InOutParent, verse::entity::StaticClass()).SetEntityName(InName));
	if (Entity == nullptr)
	{
		return nullptr;
	}
	if (FindComponent<verse::transform_component>(*Entity) == nullptr)
	{
		UE::SceneGraphAPI::CreateComponent(Entity, verse::transform_component::StaticClass());
	}
	verse::transform_component* Transform = FindComponent<verse::transform_component>(*Entity);
	if (Transform == nullptr)
	{
		return nullptr;
	}
	SetLocalTranslation(InTranslation, *Transform);
	return Entity;
}

/**
 * Puts a file's bytes back on destruction as they were on construction: a test that damages one of its package files on purpose leaves it
 * readable again, so its folder's packages can still be checked the way PackageTables checks them. An error is added to the test when the
 * file could not be read on construction or written back on destruction.
 */
class FScopedFileRestore
{
public:
	FScopedFileRestore(FAutomationTestBase& InTest, const FString& InFilename)
		: Test(InTest)
		, Filename(InFilename)
	{
		bRead = FFileHelper::LoadFileToArray(Bytes, *Filename);
		if (!bRead)
		{
			Test.AddError(FString::Printf(TEXT("The file %s could not be read before its damage: it is not put back."), *Filename));
		}
	}

	~FScopedFileRestore()
	{
		if (bRead && !FFileHelper::SaveArrayToFile(Bytes, *Filename))
		{
			Test.AddError(FString::Printf(TEXT("The damaged file %s could not be put back."), *Filename));
		}
	}

	UE_NONCOPYABLE(FScopedFileRestore);

private:
	FAutomationTestBase& Test;
	FString Filename;
	TArray<uint8> Bytes;
	bool bRead = false;
};

} // namespace UE::EntityMetaData::Tests::Guards

/**
 * The visualization mapping and the readers. The mapping fills FEntityMetaDataMeshComponentValues from the same-name properties of mesh_component,
 * with no reviewed layout (a field added to either side without its counterpart fails the record validation).
 *
 * Cases, on a saved map holding one entity with a mesh component (sort priority 6) and a transform component:
 * - mapping as registered: the mapping's record validation passes and the visualization reads Valid.
 * - mapping made unusable for the readers (what a rebuild does when it replaces the mapping's source class with one that no longer fits):
 *   the visualization reads Unavailable with RecordMappingDrift and leaves its output untouched, and an Error is logged once. The record
 *   reader gives no visualization either. The mesh path, the materials, the mesh class and the local transform still read Valid.
 * - mapping restored: the visualization reads Valid again.
 * - a mesh payload lacking fields the mapping reads (here every field but the sort priority): the visualization reads Stale with those
 *   fields in StaleSources (the missing fields are reported, not Valid), and the sort priority it holds is applied.
 * - a mesh component without payload: the visualization reads Unavailable (the component is not read as its class defaults).
 * - the missing-source check: a mapping onto FEntityMetaDataMeshComponentValues that does not exclude MeshAsset (no mesh_component property has that
 *   name) fails its validation on that field.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsRecordMappingDriftTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.RecordMappingDrift", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsRecordMappingDriftTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::Guards;
	using namespace UE::EntityMetaData;

	const FName MappingName = Rules::GetMeshVisualizationMappingName();
	const Rules::FPayloadMapping* Mapping = Rules::FindPayloadMapping(MappingName);
	UTEST_NOT_NULL("The visualization mapping is registered", Mapping);
	UTEST_TRUE("The visualization mapping is usable", Rules::IsMeshVisualizationMappingUsable());

	FGuardContent Content;
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GuardsMapping"));
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));
	const FReads Before = UE::EntityMetaData::Tests::Guards::ReadGuardContent(Content);
	UTEST_TRUE("The entity is read", Before.bFound);
	TestTrue(TEXT("The visualization reads Valid"), Before.Visualization.Status == UE::EntityMetaData::Read::EReadStatus::Valid);

	// Unusable for the readers, as a rebuild replacing the source class with one that no longer fits makes it (decided again once the
	// generated structs are dropped)
	AddExpectedError(TEXT("Payload mapping 'MeshComponentVisualization' does not fit"), EAutomationExpectedErrorFlags::Contains, -1);
	Tests::Hooks::SetPayloadMappingUnusable(MappingName, true);
	Generated::InvalidateGeneratedStructs();
	{
		ON_SCOPE_EXIT
		{
			Tests::Hooks::SetPayloadMappingUnusable(MappingName, false);
			Generated::InvalidateGeneratedStructs();
		};
		TestFalse(TEXT("The mapping is not usable"), Rules::IsMeshVisualizationMappingUsable());

		const FReads Drift = UE::EntityMetaData::Tests::Guards::ReadGuardContent(Content);
		UTEST_TRUE("The entity is read", Drift.bFound);
		TestTrue(TEXT("The visualization reads Unavailable"), Drift.Visualization.Status == UE::EntityMetaData::Read::EReadStatus::Unavailable);
		TestTrue(TEXT("The visualization says why (RecordMappingDrift)"), EnumHasAnyFlags(Drift.Visualization.Issues, EIssue::RecordMappingDrift));
		TestTrue(TEXT("The visualization output is untouched"), Drift.VisualizationOutput.Contains(TEXT("TranslucencySortPriority=4321")));
		TestFalse(TEXT("The record reader gives no visualization"), Drift.bRawVisualization);
		TestTrue(TEXT("The mesh path still reads Valid"), Drift.MeshPath.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
		TestTrue(TEXT("The materials still read Valid"), Drift.Materials.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
		TestTrue(TEXT("The mesh class still reads Valid"), Drift.MeshClass.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
		TestTrue(TEXT("The local transform still reads Valid"), Drift.LocalTransform.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
	}
	TestTrue(TEXT("Restored, the mapping is usable"), Rules::IsMeshVisualizationMappingUsable());
	TestTrue(TEXT("Restored, the visualization reads Valid"), UE::EntityMetaData::Tests::Guards::ReadGuardContent(Content).Visualization.Status == UE::EntityMetaData::Read::EReadStatus::Valid);

	// Per entity: the entity's resolved record with its mesh payload replaced
	{
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		FEntityMetaDataStore Store;
		ScanAndComposeMap(Content.MapPath, ClassMetaData, Store);
		TOptional<FEntityMetaDataComposedRecord> Copy;
		EIssue Issues = EIssue::None;
		const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		Tree->ForEachDepthFirst([&](UE::EntityMetaData::Read::FResolvedEntityId Entity, int32)
		{
			if (Tree->GetPath(Entity) == Content.EntityPath)
			{
				const UE::EntityMetaData::FMetaDataUseScope UseScope;
				if (const FEntityMetaDataComposedRecord* Record = UE::EntityMetaData::Read::FindComposedRecord(*Tree, Entity))
				{
					Copy = *Record;
					Issues = UE::EntityMetaData::Read::GetResolvedEntityIssues(*Tree, Entity);
				}
			}
		});
		UTEST_TRUE("The entity's resolved record", Copy.IsSet());
		FEntityMetaDataComposedComponent* MeshComponent = nullptr;
		for (TPair<FName, FEntityMetaDataComposedComponent>& Pair : Copy->Components)
		{
			if (Pair.Value.Class != nullptr && Pair.Value.Class->IsChildOf(verse::mesh_component::StaticClass()))
			{
				MeshComponent = &Pair.Value;
			}
		}
		UTEST_NOT_NULL("The record's mesh component", MeshComponent);

		FEntityMetaDataTestPartialMeshPayload Partial;
		Partial.TranslucencySortPriority = 9;
		MeshComponent->Payload.InitializeAs<FEntityMetaDataTestPartialMeshPayload>(Partial);
		FEntityMetaDataMeshComponentValues Fragment;
		const UE::EntityMetaData::Read::FReadResult Lacking = UE::EntityMetaData::Read::Private::ReadComponentValues(*Copy, Issues, Fragment);
		AddInfo(FString::Printf(TEXT("Payload lacking fields: %s, stale entries %s."), LexToString(Lacking.Status), *FString::Join(Lacking.GetStaleEntryTexts(), TEXT(", "))));
		TestTrue(TEXT("Payload lacking fields: Stale"), Lacking.Status == UE::EntityMetaData::Read::EReadStatus::Stale);
		TestTrue(TEXT("Payload lacking fields: a field it lacks is listed"), Lacking.StaleSources.Contains(FName(TEXT("CastShadow"))));
		TestTrue(TEXT("Payload lacking fields: the visibility it lacks is listed"), Lacking.StaleSources.Contains(FName(TEXT("VisibleInternal"))));
		TestFalse(TEXT("Payload lacking fields: the field it holds is not listed"), Lacking.StaleSources.Contains(FName(TEXT("TranslucencySortPriority"))));
		TestTrue(TEXT("Payload lacking fields: no record path and no unresolved component is listed"), Lacking.StaleFields.IsEmpty() && Lacking.UnresolvedComponents.IsEmpty());
		TestEqual(TEXT("Payload lacking fields: the field it holds is applied"), Fragment.TranslucencySortPriority, int64(9));

		MeshComponent->Payload.Reset();
		const UE::EntityMetaData::Read::FReadResult NoPayload = UE::EntityMetaData::Read::Private::ReadComponentValues(*Copy, Issues, Fragment);
		TestTrue(TEXT("No payload: Unavailable"), NoPayload.Status == UE::EntityMetaData::Read::EReadStatus::Unavailable);
	}

	// The missing-source check: MeshAsset has no same-named source
	Rules::FPayloadMapping NoExclusion;
	NoExclusion.Name = TEXT("GuardsTestNoExclusion");
	NoExclusion.GetSourceClass = []() -> const UClass* { return verse::mesh_component::StaticClass(); };
	NoExclusion.GetDestinationStruct = []() -> const UScriptStruct* { return FEntityMetaDataMeshComponentValues::StaticStruct(); };
	TArray<FString> Errors;
	NoExclusion.Validate(Errors);
	TestTrue(TEXT("A destination field with no source fails the validation"), Errors.ContainsByPredicate([](const FString& Error) { return Error.Contains(TEXT("MeshAsset has no source")); }));
	return true;
}

/**
 * A read status outside the ones EReadStatus declares (one added later), cast from a number: the dev tools that read the
 * readers' results count such a status as Unavailable (the rule of Tests::Utils::GetKnownReadStatus), and the dumps print it as Unknown
 * (LexToString). The declared statuses are kept as they are.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsUnknownReadStatusTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.UnknownReadStatus", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsUnknownReadStatusTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	const UE::EntityMetaData::Read::EReadStatus Unknown = static_cast<UE::EntityMetaData::Read::EReadStatus>(uint8(UE::EntityMetaData::Read::EReadStatus::NotPresent) + 1);
	TestTrue(TEXT("An unknown status counts as Unavailable"), UE::EntityMetaData::Tests::Utils::GetKnownReadStatus(Unknown) == UE::EntityMetaData::Read::EReadStatus::Unavailable);
	TestEqual(TEXT("An unknown status prints as Unknown"), FString(LexToString(Unknown)), FString(TEXT("Unknown")));
	for (const UE::EntityMetaData::Read::EReadStatus Known : { UE::EntityMetaData::Read::EReadStatus::Valid, UE::EntityMetaData::Read::EReadStatus::Stale, UE::EntityMetaData::Read::EReadStatus::Unavailable, UE::EntityMetaData::Read::EReadStatus::NotPresent })
	{
		TestTrue(*FString::Printf(TEXT("%s counts as itself"), LexToString(Known)), UE::EntityMetaData::Tests::Utils::GetKnownReadStatus(Known) == Known);
	}
	return true;
}

/**
 * Record rules selecting a hard reference to an object that is not a subobject are refused.
 *
 * Shown with entity_metadata_test_hard_reference_component, a mesh_component class of the ComponentTestSuite plugin with a plain hard
 * reference field TargetClass. The content's mesh component is of that class. The test registers real rules on that class that record
 * TargetClass on top of the mesh component's own rules (SetExtraRecordedPropertyRules); being registered on the derived class, those rules
 * are nearer than mesh_component's.
 *
 * Outcome: those rules are refused (AreRecordRulesRefused). The visualization, mesh path and materials readers read Unavailable with
 * RecordRulesRefused. The local transform stays Valid (the transform component's rules are not refused). With the rules restored, the
 * visualization and the local transform read Valid again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsHardReferenceRulesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.HardReferenceRulesRefused", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsHardReferenceRulesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::Guards;
	using namespace UE::EntityMetaData;

	bool bPluginEnabled = false;
	const UClass* HardReferenceClass = UE::EntityMetaData::Tests::Utils::RequireComponentTestSuiteClass(*this, TEXT("entity_metadata_test_hard_reference_component"), bPluginEnabled);
	if (!bPluginEnabled)
	{
		return true;
	}
	UTEST_NOT_NULL("entity_metadata_test_hard_reference_component class", HardReferenceClass);
	UTEST_TRUE("entity_metadata_test_hard_reference_component is a mesh component class", HardReferenceClass->IsChildOf(verse::mesh_component::StaticClass()));
	const FObjectPropertyBase* HardReference = CastField<FObjectPropertyBase>(Rules::FindPropertyByVerseName(*HardReferenceClass, TEXT("TargetClass")));
	UTEST_NOT_NULL("Its TargetClass field", HardReference);
	UTEST_TRUE("Its TargetClass field is a hard reference to an object that is not a subobject", IsPlainHardReference(*HardReferenceClass, HardReference->GetFName()));
	const FName Candidate = HardReference->GetFName();
	const UClass* TransformClass = verse::transform_component::StaticClass();
	AddInfo(FString::Printf(TEXT("Recording %s.%s."), *HardReferenceClass->GetName(), *Candidate.ToString()));
	TestFalse(TEXT("The rules are not refused as registered"), Generated::AreRecordRulesRefused(*HardReferenceClass));

	FGuardContent Content;
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GuardsRules"));
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content, HardReferenceClass));
	const FReads Before = UE::EntityMetaData::Tests::Guards::ReadGuardContent(Content);
	UTEST_TRUE("The entity is read", Before.bFound);
	TestTrue(TEXT("The visualization reads Valid"), Before.Visualization.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
	TestTrue(TEXT("The local transform reads Valid"), Before.LocalTransform.Status == UE::EntityMetaData::Read::EReadStatus::Valid);

	UE::EntityMetaData::Tests::GeneratedUtils::SetExtraRecordedPropertyRules(HardReferenceClass, Candidate);
	{
		ON_SCOPE_EXIT
		{
			UE::EntityMetaData::Tests::GeneratedUtils::SetExtraRecordedPropertyRules(nullptr, NAME_None);
		};
		TestTrue(TEXT("Rules selecting a hard reference are refused"), Generated::AreRecordRulesRefused(*HardReferenceClass));
		TestFalse(TEXT("The transform component's rules are not refused"), Generated::AreRecordRulesRefused(*TransformClass));
		const FReads During = UE::EntityMetaData::Tests::Guards::ReadGuardContent(Content);
		UTEST_TRUE("The entity is read", During.bFound);
		const TPair<const TCHAR*, const UE::EntityMetaData::Read::FReadResult*> MeshReaders[] = { { TEXT("visualization"), &During.Visualization }, { TEXT("mesh path"), &During.MeshPath }, { TEXT("materials"), &During.Materials } };
		for (const TPair<const TCHAR*, const UE::EntityMetaData::Read::FReadResult*>& Reader : MeshReaders)
		{
			AddInfo(FString::Printf(TEXT("The %s reads %s (issues %s)."), Reader.Key, LexToString(Reader.Value->Status), *LexToString(Reader.Value->Issues)));
			TestTrue(*FString::Printf(TEXT("The %s reads Unavailable"), Reader.Key), Reader.Value->Status == UE::EntityMetaData::Read::EReadStatus::Unavailable);
			TestTrue(*FString::Printf(TEXT("The %s says why (RecordRulesRefused)"), Reader.Key), EnumHasAnyFlags(Reader.Value->Issues, EIssue::RecordRulesRefused));
		}
		TestTrue(TEXT("The local transform of a component whose rules are not refused stays Valid"), During.LocalTransform.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
	}
	TestFalse(TEXT("Restored, the rules are not refused"), UE::EntityMetaData::Generated::AreRecordRulesRefused(*HardReferenceClass));
	const FReads After = UE::EntityMetaData::Tests::Guards::ReadGuardContent(Content);
	TestTrue(TEXT("Restored, the visualization reads Valid"), After.Visualization.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
	TestTrue(TEXT("Restored, the local transform reads Valid"), After.LocalTransform.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
	return true;
}

/**
 * The world transform reader is Unavailable, with UnrecordedValueSet and the origin in UnavailableFields, when the transform component of
 * the entity or of an ancestor has an origin set. Why: the metadata does not record origins.
 *
 * 5 entities placed in one map, each with a transform component:
 * - Origin_None, without an origin: Valid, with the world transform loading gives.
 * - Origin_Followed, the entity another entity's origin follows, without an origin of its own: Valid, with the world transform loading gives.
 * - Origin_Entity, with an entity_origin following Origin_Followed: Unavailable (an origin is set).
 * - Origin_EntityChild, a child of Origin_Entity without an origin of its own: Unavailable (its parent has an origin).
 * - Origin_Actor, with an actor_origin (an origin that is not an entity): Unavailable (an origin is set).
 *
 * Every case is decided against loading: Unavailable exactly when the loaded entity or an ancestor has an origin. The local transform reader
 * is not affected (Valid for all 5). The test guards that the origin is never ignored.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsTransformOriginTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.Guards.TransformOrigin", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataGuardsTransformOriginTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::Guards;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GuardsOrigin"));
	const FString Folder = TestContent.GetPackagePath();
	const FString MapPath = Folder / FString::Printf(TEXT("Origin_Map_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	FOriginCase Cases[] = { { TEXT("Origin_None") }, { TEXT("Origin_Followed") }, { TEXT("Origin_Entity") }, { TEXT("Origin_EntityChild") }, { TEXT("Origin_Actor") } };
	{
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
		verse::entity* None = CreateOriginTestEntity(Cases[0].Name, FVector(1.0, 2.0, 3.0), *LevelRoot);
		verse::entity* Followed = CreateOriginTestEntity(Cases[1].Name, FVector(1000.0, 0.0, 0.0), *LevelRoot);
		verse::entity* WithEntityOrigin = CreateOriginTestEntity(Cases[2].Name, FVector(10.0, 20.0, 30.0), *LevelRoot);
		verse::entity* Child = WithEntityOrigin != nullptr ? CreateOriginTestEntity(Cases[3].Name, FVector(0.0, 0.0, 5.0), *WithEntityOrigin) : nullptr;
		verse::entity* WithActorOrigin = CreateOriginTestEntity(Cases[4].Name, FVector(40.0, 0.0, 0.0), *LevelRoot);
		UTEST_NOT_NULL("Entities placed: Origin_None", None);
		UTEST_NOT_NULL("Entities placed: Origin_Followed", Followed);
		UTEST_NOT_NULL("Entities placed: Origin_Entity", WithEntityOrigin);
		UTEST_NOT_NULL("Entities placed: Origin_EntityChild", Child);
		UTEST_NOT_NULL("Entities placed: Origin_Actor", WithActorOrigin);

		// Saved origins (not transient), outered to the transform component as the details panel creates them
		verse::transform_component* EntityOriginTransform = FindComponent<verse::transform_component>(*WithEntityOrigin);
		UTEST_NOT_NULL("Origin_Entity's transform component", EntityOriginTransform);
		verse::entity_origin* EntityOrigin = NewObject<verse::entity_origin>(EntityOriginTransform);
		EntityOrigin->SetEntityNative(Followed);
		EntityOriginTransform->SetOrigin(TInterfaceInstance<verse::origin>(EntityOrigin));
		// The actor_origin below names no actor: Origin_Actor's transform component logs that the actor origin is not set each time it computes
		// its world transform: as a warning when the origin is set, and again when the map is loaded again, seen as a warning in the gate and at
		// Verbose when the test runs alone, so any number
		AddExpectedMessagePlain(TEXT("Actor origin not set yet"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		verse::transform_component* ActorOriginTransform = FindComponent<verse::transform_component>(*WithActorOrigin);
		UTEST_NOT_NULL("Origin_Actor's transform component", ActorOriginTransform);
		verse::actor_origin* ActorOrigin = NewObject<verse::actor_origin>(ActorOriginTransform);
		ActorOriginTransform->SetOrigin(TInterfaceInstance<verse::origin>(ActorOrigin));

		verse::entity* const Entities[] = { None, Followed, WithEntityOrigin, Child, WithActorOrigin };
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Cases); ++Index)
		{
			Cases[Index].Path = FSoftObjectPath(Entities[Index]);
		}
		UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	}

	// The metadata, read before the map is loaded again
	{
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		ScanPackageMetaData(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), FName(*MapPath), Options, Store);
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		Tree->ForEachDepthFirst([&](UE::EntityMetaData::Read::FResolvedEntityId Entity, int32)
		{
			const FSoftObjectPath Path = Tree->GetPath(Entity);
			for (FOriginCase& Case : Cases)
			{
				if (Case.Path == Path)
				{
					Case.bFound = true;
					Case.World = UE::EntityMetaData::Read::BuildWorldTransform(*Tree, Entity, Case.WorldOutput);
					FEntityMetaDataTransformComponentValues Local;
					Case.Local = UE::EntityMetaData::Read::ReadComponentValues(*Tree, Entity, Local);
				}
			}
		});
	}

	// Loading
	{
		UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
		UTEST_NOT_NULL("Map loaded", World);
		for (FOriginCase& Case : Cases)
		{
			const verse::entity* Loaded = Cast<verse::entity>(Case.Path.ResolveObject());
			if (!TestNotNull(*FString::Printf(TEXT("%s: loaded"), Case.Name), Loaded))
			{
				continue;
			}
			for (const verse::entity* Current = Loaded; Current != nullptr; Current = Current->GetParentNative())
			{
				const verse::transform_component* Transform = FindComponent<verse::transform_component>(*Current);
				Case.bLoadedHasOrigin = Case.bLoadedHasOrigin || (Transform != nullptr && Transform->GetOrigin().IsSet());
			}
			if (const verse::transform_component* Transform = FindComponent<verse::transform_component>(*Loaded))
			{
				Case.LoadedWorld = Transform->GetGlobalFTransform();
			}
		}
	}

	for (const FOriginCase& Case : Cases)
	{
		AddInfo(FString::Printf(TEXT("%s: world %s (issues %s), local %s; loaded with an origin on itself or an ancestor: %d."), Case.Name, LexToString(Case.World.Status), *LexToString(Case.World.Issues), LexToString(Case.Local.Status), int32(Case.bLoadedHasOrigin)));
		if (!TestTrue(*FString::Printf(TEXT("%s: in the metadata"), Case.Name), Case.bFound))
		{
			continue;
		}
		TestTrue(*FString::Printf(TEXT("%s: the local transform reads Valid"), Case.Name), Case.Local.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
		if (Case.bLoadedHasOrigin)
		{
			TestTrue(*FString::Printf(TEXT("%s: with an origin, the world transform reads Unavailable"), Case.Name), Case.World.Status == UE::EntityMetaData::Read::EReadStatus::Unavailable);
			TestTrue(*FString::Printf(TEXT("%s: and says why (UnrecordedValueSet)"), Case.Name), EnumHasAnyFlags(Case.World.Issues, EIssue::UnrecordedValueSet));
			TestTrue(*FString::Printf(TEXT("%s: and which value (the origin, a path of one segment)"), Case.Name), Case.World.UnavailableFields.Num() == 1 && Case.World.UnavailableFields[0].Num() == 1 && Case.World.UnavailableFields[0].ToString().Contains(TEXT("Origin")));
		}
		else
		{
			TestTrue(*FString::Printf(TEXT("%s: without an origin, the world transform reads Valid"), Case.Name), Case.World.Status == UE::EntityMetaData::Read::EReadStatus::Valid);
			TestTrue(*FString::Printf(TEXT("%s: the world transform is the one loading gives"), Case.Name), Case.WorldOutput.Equals(Case.LoadedWorld, UE_KINDA_SMALL_NUMBER));
		}
	}
	TestTrue(TEXT("Loading keeps the entity_origin"), Cases[2].bLoadedHasOrigin);
	TestTrue(TEXT("Loading keeps the actor_origin"), Cases[4].bLoadedHasOrigin);
	TestFalse(TEXT("The entity followed has no origin"), Cases[1].bLoadedHasOrigin);
	return true;
}

/**
 * Two prefab packages left holding redirectors that point at each other, as a rename can leave behind when it is undone or interrupted:
 * loading resolves neither class. The class metadata follows a prefab's redirector to the class it names
 * (HierarchyLoadingRules::FindPrefabRedirectorDestination). A chain of redirectors that comes back to a class already followed resolves to no
 * class, and the package state of either class is NoClassDefaultObject, as for any package without a class, instead of following the chain
 * again.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsPrefabRedirectorCycleTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.PrefabRedirectorCycle", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsPrefabRedirectorCycleTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_ENABLED_TEST_SETTINGS();
	using namespace UE::EntityMetaData;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("RedirectorCycle"));
	const FString Folder = TestContent.GetPackagePath();
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8);
	const FString PackageNameA = Folder / FString::Printf(TEXT("CycleA_%s"), *RunId);
	const FString PackageNameB = Folder / FString::Printf(TEXT("CycleB_%s"), *RunId);
	const FTopLevelAssetPath ClassA(FName(*PackageNameA), FName(*(FPackageName::GetShortName(PackageNameA) + TEXT("_C"))));
	const FTopLevelAssetPath ClassB(FName(*PackageNameB), FName(*(FPackageName::GetShortName(PackageNameB) + TEXT("_C"))));

	UPackage* PackageA = CreatePackage(*PackageNameA);
	UPackage* PackageB = CreatePackage(*PackageNameB);
	UObjectRedirector* RedirectorA = NewObject<UObjectRedirector>(PackageA, ClassA.GetAssetName(), RF_Public | RF_Standalone);
	UObjectRedirector* RedirectorB = NewObject<UObjectRedirector>(PackageB, ClassB.GetAssetName(), RF_Public | RF_Standalone);
	RedirectorA->DestinationObject = RedirectorB;
	RedirectorB->DestinationObject = RedirectorA;

	// The packages leave memory and disk however this ends, and the class metadata forgets what it read from them
	ON_SCOPE_EXIT
	{
		for (UPackage* Package : { PackageA, PackageB })
		{
			ResetLoaders(Package);
			ForEachObjectWithPackage(Package, [](UObject* Object) { Object->ClearFlags(RF_Public | RF_Standalone); Object->MarkAsGarbage(); return true; });
			Package->MarkAsGarbage();
		}
		ClassMetaData->InvalidatePackage(FName(*PackageNameA));
		ClassMetaData->InvalidatePackage(FName(*PackageNameB));
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	FSavePackageArgs SaveArgs;
	SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
	for (UPackage* Package : { PackageA, PackageB })
	{
		const FString Filename = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
		UTEST_TRUE(*FString::Printf(TEXT("'%s' saved"), *Package->GetName()), UPackage::SavePackage(Package, nullptr, *Filename, SaveArgs));
	}

	// Each redirector names the other's path
	for (const FTopLevelAssetPath& ClassPath : { ClassA, ClassB })
	{
		FString Filename;
		FSoftObjectPath Destination;
		UTEST_TRUE(*FString::Printf(TEXT("'%s' is on disk"), *ClassPath.ToString()), FPackageName::DoesPackageExist(ClassPath.GetPackageName().ToString(), &Filename));
		UTEST_TRUE(*FString::Printf(TEXT("'%s' holds a redirector the metadata reads"), *ClassPath.ToString()), ReadRedirectorDestination(Filename, ClassPath.GetAssetName(), Destination));
		TestEqual(*FString::Printf(TEXT("'%s' redirects to the other class"), *ClassPath.ToString()), Destination.GetAssetPath(), ClassPath == ClassA ? ClassB : ClassA);
	}

	AddExpectedMessage(TEXT("is redirected to itself through a chain of redirectors"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 0);
	ClassMetaData->InvalidatePackage(FName(*PackageNameA));
	ClassMetaData->InvalidatePackage(FName(*PackageNameB));
	TestNull(TEXT("The cycle resolves to no class from A"), ClassMetaData->FindOrLoad(ClassA));
	TestNull(TEXT("The cycle resolves to no class from B"), ClassMetaData->FindOrLoad(ClassB));
	TestTrue(TEXT("A's package state: no class"), ClassMetaData->GetPackageState(ClassA) == EEntityClassPackageState::NoClassDefaultObject);
	TestTrue(TEXT("B's package state: no class"), ClassMetaData->GetPackageState(ClassB) == EEntityClassPackageState::NoClassDefaultObject);
	return true;
}

/**
 * StaleRecord is decided on every compose, as the other compose-time issues are: a record naming a component class the metadata cannot
 * find is stale while the class is missing, and no longer once the class can be found again, without the package being read again. The class is
 * made missing with a runtime class redirect to a class that does not exist in a package on disk (the content's map), which reads as a
 * removed class; removing the redirect is what a class coming back (a plugin mounted again) looks like to composing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsStaleRecordEachComposeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.StaleRecordDecidedEachCompose", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsStaleRecordEachComposeTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::Guards;

	FGuardContent Content;
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GuardsStaleRecord"));
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), Content));
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);

	FEntityMetaDataStore Store;
	FScanOptions Options;
	Options.ClassProvider = ClassMetaData;
	UTEST_TRUE("The map's metadata read", ScanPackageMetaData(FPackageName::LongPackageNameToFilename(Content.MapPath, FPackageName::GetMapPackageExtension()), FName(*Content.MapPath), Options, Store));
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	const FEntityMetaDataId Id = Store.FindEntity(Content.EntityPath);
	UTEST_TRUE("The entity is in the metadata", Id.IsSet());
	TestFalse(*FString::Printf(TEXT("Before: not stale (issues: %s)"), *LexToString(Store.GetEntityIssues(Id))), EnumHasAnyFlags(Store.GetEntityIssues(Id), EIssue::StaleRecord));

	const TArray<FCoreRedirect> Redirects = { FCoreRedirect(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(FTopLevelAssetPath(verse::mesh_component::StaticClass())), FCoreRedirectObjectName(Content.MapPath + TEXT(".NoSuchClassForGuardsTest"))) };
	const TCHAR* RedirectSource = TEXT("EntityMetaDataGuardsTest");
	bool bRedirected = false;
	ON_SCOPE_EXIT
	{
		if (bRedirected)
		{
			FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
		}
	};
	// The compose under the redirect leaves the entity's mesh component out, its class not found, and reports the entity not usable (StaleRecord)
	AddExpectedMessagePlain(TEXT("which is not in memory; it is left out"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	FCoreRedirects::AddRedirectList(Redirects, RedirectSource);
	bRedirected = true;
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	TestTrue(*FString::Printf(TEXT("The mesh class missing: stale (issues: %s)"), *LexToString(Store.GetEntityIssues(Id))), EnumHasAnyFlags(Store.GetEntityIssues(Id), EIssue::StaleRecord));

	FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
	bRedirected = false;
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	TestFalse(*FString::Printf(TEXT("The mesh class found again, composed again without a new read: not stale (issues: %s)"), *LexToString(Store.GetEntityIssues(Id))), EnumHasAnyFlags(Store.GetEntityIssues(Id), EIssue::StaleRecord));
	TestTrue(TEXT("The entity is usable again"), Store.IsEntityUsable(Id));
	return true;
}

/**
 * Hierarchy issues are decided at any depth: the store's tree comes from path prefixes, so it has no cycle and needs no bound. Shown in memory with
 * a chain of 41 entities under a level root, the first of a class loading cannot find (no package holds it): loading creates none of them, so
 * each carries ClassMissing down to the deepest, whose mesh reader says NotPresent.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsTreeIssuesAtAnyDepthTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.TreeIssuesAtAnyDepth", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsTreeIssuesAtAnyDepthTest::RunTest(const FString& Parameters)
{
	UE_ENTITY_METADATA_ENABLED_TEST_SETTINGS();
	using namespace UE::EntityMetaData;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const FTopLevelAssetPath MissingClass(FName(TEXT("/Game/EntityMetaDataGuardsNoSuchFolder/NoSuchPrefab")), FName(TEXT("NoSuchPrefab_C")));
	UTEST_FALSE("No package holds the missing class", FPackageName::DoesPackageExist(MissingClass.GetPackageName().ToString()));

	FPackageContents Contents;
	Contents.PackageName = FName(TEXT("/Game/EntityMetaDataGuardsTreeDepth/TreeDepth_Map"));
	FString Path = TEXT("/Game/EntityMetaDataGuardsTreeDepth/TreeDepth_Map.TreeDepth_Map:PersistentLevel.LevelRoot");
	static constexpr int32 NumBelowRoot = 41;
	TArray<FSoftObjectPath> Chain;
	for (int32 Depth = 0; Depth <= NumBelowRoot; ++Depth)
	{
		if (Depth > 0)
		{
			Path += FString::Printf(TEXT(".E%d"), Depth);
		}
		FPackageEntity& Entity = Contents.Entities.AddDefaulted_GetRef();
		Entity.Path = FSoftObjectPath(Path);
		Entity.ClassPath = Depth == 1 ? MissingClass : FTopLevelAssetPath(verse::entity::StaticClass());
		Chain.Add(Entity.Path);
	}
	// The contents hold no record: the level root is reported not usable (RecordMissing), and so is E1 (ClassMissing); the entities below E1,
	// ClassMissing under a ClassMissing parent, are reported at Verbose only
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	FEntityMetaDataStore Store;
	Store.ApplyPackage(Contents);
	Compose::ComposeDirtyEntities(ClassMetaData, Store);

	for (int32 Depth = 1; Depth <= NumBelowRoot; ++Depth)
	{
		const FEntityMetaDataId Id = Store.FindEntity(Chain[Depth]);
		if (!TestTrue(*FString::Printf(TEXT("Depth %d is in the store"), Depth), Id.IsSet()))
		{
			continue;
		}
		const EIssue Issues = Store.GetEntityIssues(Id);
		TestTrue(*FString::Printf(TEXT("Depth %d: ClassMissing (issues: %s)"), Depth, *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::ClassMissing));
	}
	const FEntityMetaDataId Deepest = Store.FindEntity(Chain.Last());
	UTEST_TRUE("The deepest entity is in the store", Deepest.IsSet());
	// The deepest entity sits under a class loading cannot find: loading does not create it, so the resolved tree has no node for it (what its
	// readers answer NotPresent for)
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	TestFalse(TEXT("The deepest entity's mesh reader says NotPresent: no node in the resolved tree"), Tree->FindByStoreEntity(Deepest).IsSet());
	return true;
}

/**
 * The resolved walk goes down to any depth: shown in memory with a chain of 41 plain entities under a level root, which the resolved entity
 * tree holds completely (a node per entity), the deepest at depth 41.
 * The test guards against a depth bound in the walk (the walk once stopped at depth 32).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsResolvedWalkAtAnyDepthTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.ResolvedWalkAtAnyDepth", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsResolvedWalkAtAnyDepthTest::RunTest(const FString& Parameters)
{
	UE_ENTITY_METADATA_ENABLED_TEST_SETTINGS();
	using namespace UE::EntityMetaData;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	FPackageContents Contents;
	Contents.PackageName = FName(TEXT("/Game/EntityMetaDataGuardsWalkDepth/WalkDepth_Map"));
	FString Path = TEXT("/Game/EntityMetaDataGuardsWalkDepth/WalkDepth_Map.WalkDepth_Map:PersistentLevel.LevelRoot");
	static constexpr int32 NumBelowRoot = 41;
	for (int32 Depth = 0; Depth <= NumBelowRoot; ++Depth)
	{
		if (Depth > 0)
		{
			Path += FString::Printf(TEXT(".E%d"), Depth);
		}
		FPackageEntity& Entity = Contents.Entities.AddDefaulted_GetRef();
		Entity.Path = FSoftObjectPath(Path);
		Entity.ClassPath = FTopLevelAssetPath(verse::entity::StaticClass());
	}
	// The contents hold no record: each entity of the chain, the level root and the 41 below it, is reported not usable (RecordMissing) once
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, NumBelowRoot + 1);
	FEntityMetaDataStore Store;
	Store.ApplyPackage(Contents);
	Compose::ComposeDirtyEntities(ClassMetaData, Store);

	int32 NumVisited = 0;
	int32 Deepest = -1;
	FSoftObjectPath DeepestPath;
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	Tree->ForEachDepthFirst([&Tree, &NumVisited, &Deepest, &DeepestPath](UE::EntityMetaData::Read::FResolvedEntityId Entity, int32 Depth)
	{
		++NumVisited;
		if (Depth > Deepest)
		{
			Deepest = Depth;
			DeepestPath = Tree->GetPath(Entity);
		}
	});
	TestEqual(TEXT("Every entity of the chain is visited"), NumVisited, NumBelowRoot + 1);
	TestEqual(TEXT("The deepest visit is at depth 41"), Deepest, NumBelowRoot);
	TestEqual(TEXT("The deepest visit is the end of the chain"), DeepestPath.ToString(), Path);
	return true;
}

/**
 * A prefab that holds an instance of itself, directly or through another prefab, describes an endless tree. The resolved walk stops at a
 * template-only instance root whose prefab is already expanded among its ancestors. Whether such content can be made:
 * - the entity API refuses it. Shown with a prefab P, and two prefabs A and B where B's template holds an instance of A (AInB): adding an
 *   instance of P to P's own template (P's class default object), or an instance of B to A's template, is refused
 *   (UE::SceneGraphUtil::CanParentInstance: "Attachment would be recursive."; UE::SceneGraphAPI::AddEntity: false, with the "circular
 *   inheritance detected" Warning of verse::entity::AddEntitiesInternal). Each template is unchanged once compiled and saved.
 *   UE::SceneGraphAPI::CreateEntity asserts on the same refusal, so the test does not call CreateEntity on a template. This part of the test
 *   fails the day the engine accepts such an edit.
 * - UE::SceneGraphUtil::CreatePrefabFromEntity does not check. Shown with an empty prefab C, made from a root entity CRoot holding an
 *   instance of C named Inner: C's template gets Inner, an instance of C itself, and C saves. Inner was created while C's template was still
 *   empty, so the save records that Inner removed its inherited child Inner. Outcome: the walk over an instance of C ends, and no instance of
 *   C is expanded under a template-only instance of C. Loading such a file drops Inner from C's template again (the linker hands the class
 *   default object a placeholder for Inner, which entity::Serialize clears), so this content never reaches the walk's own check for a recursive prefab instance.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsPrefabHoldingItselfTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.PrefabHoldingItself", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsPrefabHoldingItselfTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GuardsPrefabHoldingItself"));
	const FString Folder = TestContent.GetPackagePath();
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("A blank map was created", World);
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	const auto CreateRoot = [LevelRoot](const TCHAR* Name) -> verse::entity*
	{
		verse::entity* Root = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(Name));
		UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Root);
		return Root;
	};
	const auto MakePrefab = [&Folder](verse::entity* Root, const TCHAR* AssetName) -> UEntityPrefab*
	{
		UEntityPrefab* Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(AssetName, Folder / AssetName);
		return Prefab != nullptr && UE::SceneGraphUtil::CreatePrefabFromEntity(Root, Prefab) != nullptr ? Prefab : nullptr;
	};

	// The entity API: P's template refuses an instance of P, and A's template an instance of B, which holds an instance of A
	UEntityPrefab* P = MakePrefab(CreateRoot(TEXT("PRoot")), TEXT("SelfP"));
	UTEST_NOT_NULL("P was made", P);
	UEntityPrefab* A = MakePrefab(CreateRoot(TEXT("ARoot")), TEXT("SelfA"));
	UTEST_NOT_NULL("A was made", A);
	verse::entity* BRoot = CreateRoot(TEXT("BRoot"));
	UE::SceneGraphAPI::CreateEntity(BRoot, A->GeneratedClass.Get(), FName(TEXT("AInB")));
	UEntityPrefab* B = MakePrefab(BRoot, TEXT("SelfB"));
	UTEST_NOT_NULL("B was made", B);
	AddExpectedMessage(TEXT("circular inheritance detected"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 2);
	const TPair<UEntityPrefab*, UClass*> Refused[] = { { P, P->GeneratedClass.Get() }, { A, B->GeneratedClass.Get() } };
	for (const TPair<UEntityPrefab*, UClass*>& Case : Refused)
	{
		const FString Label = FString::Printf(TEXT("%s's template, an instance of %s"), *Case.Key->GetName(), *Case.Value->GetName());
		verse::entity* Template = Case.Key->GeneratedClass->GetDefaultObject<verse::entity>();
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s: the template"), *Label), Template);
		const TSubclassOf<verse::entity> ChildClass(Case.Value);
		FText Error;
		TestFalse(*FString::Printf(TEXT("%s: CanParentInstance refuses it"), *Label), UE::SceneGraphUtil::CanParentInstance(Template, ChildClass, &Error));
		TestEqual(*FString::Printf(TEXT("%s: the reason"), *Label), Error.ToString(), FString(TEXT("Attachment would be recursive.")));
		verse::entity* Child = UE::SceneGraphAPI::ConstructEntity(Template, ChildClass, FName(TEXT("Cycle")));
		TestFalse(*FString::Printf(TEXT("%s: AddEntity refuses it"), *Label), UE::SceneGraphAPI::AddEntity(Template, Child));
		Child->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
		Child->MarkAsGarbage();
		FKismetEditorUtilities::CompileBlueprint(Case.Key, EBlueprintCompileOptions::SkipSave);
		UTEST_TRUE(*FString::Printf(TEXT("%s: the prefab was saved"), *Label), UE::EntityMetaData::Tests::Utils::SavePrefab(*Case.Key));
		Template = Case.Key->GeneratedClass->GetDefaultObject<verse::entity>();
		TestTrue(*FString::Printf(TEXT("%s: the template holds no entity"), *Label), Template != nullptr && Template->GetEntities().IsEmpty());
	}

	// CreatePrefabFromEntity: C's template gets an instance of C
	UEntityPrefab* C = UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("SelfC"), Folder / TEXT("SelfC"));
	UTEST_NOT_NULL("C was created empty", C);
	verse::entity* CRoot = CreateRoot(TEXT("CRoot"));
	UE::SceneGraphAPI::CreateEntity(CRoot, C->GeneratedClass.Get(), FName(TEXT("Inner")));
	UTEST_NOT_NULL("C was made from its root", UE::SceneGraphUtil::CreatePrefabFromEntity(CRoot, C));
	const verse::entity* CTemplate = C->GeneratedClass->GetDefaultObject<verse::entity>();
	UTEST_NOT_NULL("C's template", CTemplate);
	UTEST_EQUAL("C's template holds one entity", CTemplate->GetEntities().Num(), 1);
	TestTrue(TEXT("C's template holds an instance of C"), CTemplate->GetEntities()[0]->GetClass() == C->GeneratedClass.Get());
	UTEST_TRUE("C was saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*C));

	// The walk over an instance of C in a store
	AddExpectedMessage(TEXT("references itself through its template tree or parent chain"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 0);
	AddExpectedMessage(TEXT("is not usable: RecordMissing"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	FPackageContents Contents;
	Contents.PackageName = FName(*(Folder / TEXT("SelfWalk_Map")));
	const FString RootPath = FString::Printf(TEXT("%s.SelfWalk_Map:PersistentLevel.LevelRoot"), *Contents.PackageName.ToString());
	FPackageEntity& Root = Contents.Entities.AddDefaulted_GetRef();
	Root.Path = FSoftObjectPath(RootPath);
	Root.ClassPath = FTopLevelAssetPath(verse::entity::StaticClass());
	FPackageEntity& Placed = Contents.Entities.AddDefaulted_GetRef();
	Placed.Path = FSoftObjectPath(RootPath + TEXT(".Placed"));
	Placed.ClassPath = FTopLevelAssetPath(C->GeneratedClass.Get());
	FEntityMetaDataStore Store;
	Store.ApplyPackage(Contents);
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	const FEntityClassMetaData* CClass = ClassMetaData->FindOrLoad(FTopLevelAssetPath(C->GeneratedClass.Get()));
	UTEST_NOT_NULL("C's class metadata", CClass);

	int32 NumVisited = 0;
	int32 NumCBelowTemplateOnlyC = 0;
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	// A template-only instance of C: a template-only node whose own prefab class is C's
	auto IsTemplateOnlyC = [&Tree, CClass](UE::EntityMetaData::Read::FResolvedEntityId InNode)
	{
		return !Tree->HasStoreEntity(InNode) && Tree->GetOwnPrefabClass(InNode) == CClass->ClassPath;
	};
	Tree->ForEachDepthFirst([&Tree, &IsTemplateOnlyC, &NumVisited, &NumCBelowTemplateOnlyC](UE::EntityMetaData::Read::FResolvedEntityId Entity, int32 Depth)
	{
		++NumVisited;
		const bool bTemplateOnlyC = IsTemplateOnlyC(Entity);
		for (UE::EntityMetaData::Read::FResolvedEntityId Above = Tree->GetParent(Entity); bTemplateOnlyC && Above.IsSet(); Above = Tree->GetParent(Above))
		{
			if (IsTemplateOnlyC(Above))
			{
				++NumCBelowTemplateOnlyC;
				break;
			}
		}
	});
	TestTrue(*FString::Printf(TEXT("The walk ends within the level root, the instance and the template's instance (%d visited)"), NumVisited), NumVisited >= 2 && NumVisited <= 3);
	TestEqual(TEXT("No instance of C is expanded below a template-only instance of C"), NumCBelowTemplateOnlyC, 0);
	return true;
}

/**
 * The guards against a record the readers cannot trust, on content that holds or derives from the test's truck prefab (PrepareTruckPrefab,
 * made once in the test's one folder). Each sub-check makes its own map in that folder (MakeInstanceContent: an instance of the truck prefab
 * overriding its mesh's sort priority, and a plain sibling with a mesh of its own; or a prefab and a map of its own), saves it, damages or
 * fails what it guards against, and reads the map again. The sub-checks, each named after what it checks:
 * - Parity.Guards.OtherFormatVersionInstance: a record written in another format version is dropped and its entity flagged
 *   MetaDataUnreadable: an instance whose own record is dropped would otherwise read its prefab's values as valid, as if it had overridden
 *   nothing. Shown with the instance content saved with its records written in another version: the instance reads Unavailable, not the
 *   prefab's sort priority.
 * - Parity.Guards.WriterFailureNotRepresentable: a component the writer cannot write is listed without its values and its record marked
 *   NotRepresentable: empty values would read as "this level changes nothing in it", the prefab's values for an inherited component, while
 *   the level overrode them. The same when the components map itself cannot be written: the record then lists no component at all. No
 *   content makes the writer fail, so a test hook makes each failing step fail in turn for the instance (Tests::Hooks::SetWriterFailure): the
 *   capture of the counterpart in the prefab, the capture of the component itself, the write of its values, and the write of the components
 *   map. Each time the instance's record is NotRepresentable and every reader says Unavailable with that issue, while the sibling, which
 *   nothing made fail, still reads Valid. An inherited component with no operations of its own is not listed and needs no parent: with an
 *   instance that overrides nothing, a failing capture of the counterpart or write of the values touches nothing the record holds, so the
 *   record is not NotRepresentable and the instance reads Valid.
 * - Parity.Guards.UnreadableIndex: a package whose structured metadata index cannot be read loses every record it holds: no entry can be
 *   found without the index. Every entity of the package is flagged MetaDataUnreadable, so none of them reads as inheriting everything from
 *   its levels (the instance would read its prefab's values as valid). Shown with the instance content: the index version field of the
 *   map's section is overwritten in its file, then the map is read again; the instance and the plain sibling both read Unavailable
 *   (unflagged, the instance would read Valid).
 * - Parity.Guards.UnreadablePayload: a payload the scan cannot decode is dropped and its entity flagged MetaDataUnreadable, which every
 *   reader answers Unavailable: kept, the half-read record would compose as an instance that overrides nothing (or, read before its first
 *   field, as an entity with no component) and read valid. Shown with the instance content: the bytes of the instance's record are
 *   overwritten in the file, then the map is read again. The instance reads Unavailable; the sibling still reads its own values.
 * - Parity.Guards.UnreadableParentLevelPayload: a prefab level whose record the scan could not use is as unknown as a prefab saved without
 *   metadata: an entity reading through that level reads BaseUnavailable instead of the values of the prefab it inherits from. Shown with a
 *   prefab P derived from the truck prefab (P sets its mesh's sort priority to 6 and adds a child entity of its own), and two instances of P
 *   in a map M: one overriding the sort priority (7) and one untouched. Before the damage, the untouched instance reads P's sort priority 6.
 *   Then the bytes of the record of P's root are overwritten in P's file (the record of P's child stays readable), and map M is read again.
 *   Both instances read Unavailable with BaseUnavailable, not the truck prefab's values (P's record is unknown).
 *
 * Every event a sub-check adds has the sub-check's name for its context, and a sub-check that stops at a failed condition ends that
 * sub-check only: the next one runs. The test hooks a sub-check sets for its save (Tests::Hooks::SetWrittenFormatVersion,
 * Tests::Hooks::SetWriterFailure) hold for every save until cleared: each is cleared right after the save it was set for, and again when its
 * sub-check ends, so the next sub-check saves without it. A sub-check that damages a file puts the file's bytes back when it ends
 * (FScopedFileRestore), so the folder's packages are checked at the end the way PackageTables checks them.
 *
 * The order: a warning the test expects holds from the moment it is added to the end of the test, so the sub-checks that expect none run
 * first, then UnreadableIndex (its index warning) and UnreadablePayload (its payload warning); last UnreadableParentLevelPayload, which also
 * expects the payload warning, and is the only one that makes a prefab of its own (P) and damages a prefab's file.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsInstanceFaultsTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.Guards.InstanceFaults", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataGuardsInstanceFaultsTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::Guards;

	// The sub-checks that damage one of their own files on purpose put its bytes back when they end (FScopedFileRestore), so the test
	// folder's packages are checked the way PackageTables checks them
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GuardsInstanceFaults"));
	const FString Folder = TestContent.GetPackagePath();
	ON_SCOPE_EXIT
	{
		UE::EntityMetaData::Tests::Hooks::SetWrittenFormatVersion(INDEX_NONE);
		UE::EntityMetaData::Tests::Hooks::SetWriterFailure(UE::EntityMetaData::Tests::Hooks::EWriterFailure::None, FSoftObjectPath());
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	// The truck prefab the instance content holds an instance of, and P derives from, generated in the test's folder
	const UEntityPrefab* Truck = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, Folder);
	if (Truck == nullptr)
	{
		return true;
	}

	const auto RunSubCheck = [this](const TCHAR* InName, TFunctionRef<bool()> InSubCheck)
	{
		PushContext(InName);
		const bool bRanToItsEnd = InSubCheck();
		PopContext();
		AddInfo(FString::Printf(TEXT("[%s] %s"), InName, bRanToItsEnd ? TEXT("ran to its end") : TEXT("stopped at a failed condition")));
	};

	RunSubCheck(TEXT("Parity.Guards.OtherFormatVersionInstance"), [&]() -> bool
	{
		ON_SCOPE_EXIT
		{
			UE::EntityMetaData::Tests::Hooks::SetWrittenFormatVersion(INDEX_NONE);
			UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		};
		FInstanceContent Content;
		const bool bMade = MakeInstanceContent(*this, Folder, *Truck, Content, []() { UE::EntityMetaData::Tests::Hooks::SetWrittenFormatVersion(FEntityMetaDataSavedRecord::CurrentFormatVersion + 1); });
		UE::EntityMetaData::Tests::Hooks::SetWrittenFormatVersion(INDEX_NONE);
		if (!bMade)
		{
			return false;
		}

		FEntityMetaDataStore Store;
		ScanAndComposeMap(Content.MapPath, ClassMetaData, Store);
		const FEntityMetaDataId InstanceId = Store.FindEntity(Content.InstancePath);
		UTEST_TRUE("The instance is in the store", InstanceId.IsSet());
		TestTrue(*FString::Printf(TEXT("The instance is flagged MetaDataUnreadable (issues: %s)"), *LexToString(Store.GetEntityIssues(InstanceId))), EnumHasAnyFlags(Store.GetEntityIssues(InstanceId), EIssue::MetaDataUnreadable));
		TestNull(TEXT("The record of another version is not kept"), Store.FindMetadata<FEntityMetaDataSavedRecord>(InstanceId));
		const FReads Instance = ReadFromStore(Store, ClassMetaData, Content.InstancePath);
		UTEST_TRUE("The instance is read", Instance.bFound);
		TestEqual(*FString::Printf(TEXT("The instance's visualization reads Unavailable, not the prefab's values (%s)"), *Instance.VisualizationOutput), FString(LexToString(Instance.Visualization.Status)), FString(LexToString(UE::EntityMetaData::Read::EReadStatus::Unavailable)));
		return true;
	});

	RunSubCheck(TEXT("Parity.Guards.WriterFailureNotRepresentable"), [&]() -> bool
	{
		using namespace UE::EntityMetaData::Generated;
		ON_SCOPE_EXIT
		{
			Tests::Hooks::SetWriterFailure(Tests::Hooks::EWriterFailure::None, FSoftObjectPath());
			UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		};
		// Each failing step logs that the instance's component (or, for the components map, its components) could not be saved as a generated
		// record: the counterpart capture finds no parent level to write over (1), the own capture fails for each of its 3 components (3), the
		// values write (1) and the components map write (1). Each of the 4 instances is then reported not usable (NotRepresentable) twice: by
		// the editor's store when the save commits it, and by the sub-check's own scan
		AddExpectedMessagePlain(TEXT("could not be saved as a generated record"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 6);
		AddExpectedMessagePlain(TEXT("is not usable: NotRepresentable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 8);
		const TPair<Tests::Hooks::EWriterFailure, const TCHAR*> Failures[] = { { Tests::Hooks::EWriterFailure::CounterpartCapture, TEXT("counterpart capture") }, { Tests::Hooks::EWriterFailure::ComponentCapture, TEXT("own capture") }, { Tests::Hooks::EWriterFailure::ComponentSave, TEXT("values write") }, { Tests::Hooks::EWriterFailure::ComponentsWrite, TEXT("components map write") } };
		for (const TPair<Tests::Hooks::EWriterFailure, const TCHAR*>& Failure : Failures)
		{
			FInstanceContent Content;
			const bool bMade = MakeInstanceContent(*this, Folder, *Truck, Content, [&Failure, &Content]() { Tests::Hooks::SetWriterFailure(Failure.Key, Content.InstancePath); });
			Tests::Hooks::SetWriterFailure(Tests::Hooks::EWriterFailure::None, FSoftObjectPath());
			if (!bMade)
			{
				return false;
			}

			FEntityMetaDataStore Store;
			ScanAndComposeMap(Content.MapPath, ClassMetaData, Store);
			const FEntityMetaDataId InstanceId = Store.FindEntity(Content.InstancePath);
			if (!TestTrue(*FString::Printf(TEXT("%s: the instance is in the store"), Failure.Value), InstanceId.IsSet()))
			{
				continue;
			}
			const FEntityMetaDataSavedRecord* Record = Store.FindMetadata<FEntityMetaDataSavedRecord>(InstanceId);
			TestTrue(*FString::Printf(TEXT("%s: the instance's record is written and marked NotRepresentable"), Failure.Value), Record != nullptr && Record->bNotRepresentable);
			const FReads Instance = ReadFromStore(Store, ClassMetaData, Content.InstancePath);
			if (!TestTrue(*FString::Printf(TEXT("%s: the instance is read"), Failure.Value), Instance.bFound))
			{
				continue;
			}
			const TPair<const TCHAR*, const Read::FReadResult*> InstanceReads[] = { { TEXT("visualization"), &Instance.Visualization }, { TEXT("mesh path"), &Instance.MeshPath }, { TEXT("materials"), &Instance.Materials }, { TEXT("local transform"), &Instance.LocalTransform }, { TEXT("mesh class"), &Instance.MeshClass } };
			for (const TPair<const TCHAR*, const Read::FReadResult*>& Read : InstanceReads)
			{
				TestEqual(*FString::Printf(TEXT("%s: the instance's %s reads Unavailable, not the prefab's values (issues: %s)"), Failure.Value, Read.Key, *LexToString(Read.Value->Issues)), FString(LexToString(Read.Value->Status)), FString(LexToString(Read::EReadStatus::Unavailable)));
				TestTrue(*FString::Printf(TEXT("%s: the instance's %s says NotRepresentable"), Failure.Value, Read.Key), EnumHasAnyFlags(Read.Value->Issues, EIssue::NotRepresentable));
			}
			const FReads Sibling = ReadFromStore(Store, ClassMetaData, Content.SiblingPath);
			TestTrue(*FString::Printf(TEXT("%s: the sibling is read"), Failure.Value), Sibling.bFound);
			TestEqual(*FString::Printf(TEXT("%s: the sibling's visualization still reads Valid (%s)"), Failure.Value, *Sibling.VisualizationOutput), FString(LexToString(Sibling.Visualization.Status)), FString(LexToString(Read::EReadStatus::Valid)));
		}

		// An instance that overrides nothing: its components are inherited and untouched, so the steps that only a listed component runs fail
		// for none of them
		const TPair<Tests::Hooks::EWriterFailure, const TCHAR*> UntouchedFailures[] = { { Tests::Hooks::EWriterFailure::CounterpartCapture, TEXT("untouched, counterpart capture") }, { Tests::Hooks::EWriterFailure::ComponentSave, TEXT("untouched, values write") } };
		for (const TPair<Tests::Hooks::EWriterFailure, const TCHAR*>& Failure : UntouchedFailures)
		{
			FInstanceContent Content;
			const bool bMade = MakeInstanceContent(*this, Folder, *Truck, Content, [&Failure, &Content]() { Tests::Hooks::SetWriterFailure(Failure.Key, Content.InstancePath); }, /*bInOverrideInstance*/ false);
			Tests::Hooks::SetWriterFailure(Tests::Hooks::EWriterFailure::None, FSoftObjectPath());
			if (!bMade)
			{
				return false;
			}

			FEntityMetaDataStore Store;
			ScanAndComposeMap(Content.MapPath, ClassMetaData, Store);
			const FEntityMetaDataId InstanceId = Store.FindEntity(Content.InstancePath);
			if (!TestTrue(*FString::Printf(TEXT("%s: the instance is in the store"), Failure.Value), InstanceId.IsSet()))
			{
				continue;
			}
			const FEntityMetaDataSavedRecord* Record = Store.FindMetadata<FEntityMetaDataSavedRecord>(InstanceId);
			TestTrue(*FString::Printf(TEXT("%s: the instance's record is written and not marked NotRepresentable"), Failure.Value), Record != nullptr && !Record->bNotRepresentable);
			const FReads Instance = ReadFromStore(Store, ClassMetaData, Content.InstancePath);
			if (!TestTrue(*FString::Printf(TEXT("%s: the instance is read"), Failure.Value), Instance.bFound))
			{
				continue;
			}
			TestEqual(*FString::Printf(TEXT("%s: the instance's visualization reads Valid (issues: %s)"), Failure.Value, *LexToString(Instance.Visualization.Issues)), FString(LexToString(Instance.Visualization.Status)), FString(LexToString(Read::EReadStatus::Valid)));
			TestFalse(*FString::Printf(TEXT("%s: the instance's visualization does not say NotRepresentable"), Failure.Value), EnumHasAnyFlags(Instance.Visualization.Issues, EIssue::NotRepresentable));
		}
		return true;
	});

	RunSubCheck(TEXT("Parity.Guards.UnreadableIndex"), [&]() -> bool
	{
		ON_SCOPE_EXIT
		{
			UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		};
		FInstanceContent Content;
		if (!MakeInstanceContent(*this, Folder, *Truck, Content))
		{
			return false;
		}

		// The index's version field follows its total size, at the section's offset the offset table gives
		const FString MapFile = FPackageName::LongPackageNameToFilename(Content.MapPath, FPackageName::GetMapPackageExtension());
		int64 VersionOffset = INDEX_NONE;
		{
			FPackageReader Reader;
			UTEST_TRUE("The map's file opens", Reader.OpenPackageFile(MapFile));
			const FPackageOffsetTable::FSpan Span = Reader.GetOffsetTable().Find(UE::PackageStructuredMetadata::SpotName);
			UTEST_TRUE("The map has a structured metadata section", (bool)Span);
			VersionOffset = Span.Offset + int64(sizeof(int64));
		}
		const FScopedFileRestore RestoreMapFile(*this, MapFile);
		TArray<uint8> Bytes;
		UTEST_TRUE("The map's file is read", FFileHelper::LoadFileToArray(Bytes, *MapFile) && VersionOffset + 4 <= Bytes.Num());
		FMemory::Memset(Bytes.GetData() + VersionOffset, 0xFF, 4);
		UTEST_TRUE("The index's version damaged in the map's file", FFileHelper::SaveArrayToFile(Bytes, *MapFile));
		AddExpectedMessage(TEXT("Could not read the package structured metadata"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 0);

		FEntityMetaDataStore Store;
		ScanAndComposeMap(Content.MapPath, ClassMetaData, Store);
		for (const TPair<const TCHAR*, FSoftObjectPath>& Entity : { TPair<const TCHAR*, FSoftObjectPath>(TEXT("instance"), Content.InstancePath), TPair<const TCHAR*, FSoftObjectPath>(TEXT("sibling"), Content.SiblingPath) })
		{
			const FEntityMetaDataId Id = Store.FindEntity(Entity.Value);
			if (!TestTrue(*FString::Printf(TEXT("The %s is in the store"), Entity.Key), Id.IsSet()))
			{
				continue;
			}
			TestTrue(*FString::Printf(TEXT("The %s is flagged MetaDataUnreadable (issues: %s)"), Entity.Key, *LexToString(Store.GetEntityIssues(Id))), EnumHasAnyFlags(Store.GetEntityIssues(Id), EIssue::MetaDataUnreadable));
			const FReads Read = ReadFromStore(Store, ClassMetaData, Entity.Value);
			TestEqual(*FString::Printf(TEXT("The %s's visualization reads Unavailable"), Entity.Key), FString(LexToString(Read.Visualization.Status)), FString(LexToString(Read::EReadStatus::Unavailable)));
		}
		return true;
	});

	RunSubCheck(TEXT("Parity.Guards.UnreadablePayload"), [&]() -> bool
	{
		ON_SCOPE_EXIT
		{
			UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		};
		FInstanceContent Content;
		if (!MakeInstanceContent(*this, Folder, *Truck, Content))
		{
			return false;
		}

		{
			FEntityMetaDataStore Store;
			ScanAndComposeMap(Content.MapPath, ClassMetaData, Store);
			const FReads Instance = ReadFromStore(Store, ClassMetaData, Content.InstancePath);
			UTEST_TRUE("Before: the instance is read", Instance.bFound);
			TestEqual(TEXT("Before: the instance's visualization reads Valid"), FString(LexToString(Instance.Visualization.Status)), FString(LexToString(UE::EntityMetaData::Read::EReadStatus::Valid)));
		}

		const FString MapFile = FPackageName::LongPackageNameToFilename(Content.MapPath, FPackageName::GetMapPackageExtension());
		const FScopedFileRestore RestoreMapFile(*this, MapFile);
		UTEST_TRUE("The instance's record damaged in the map's file", DamagePayload(MapFile, FName(*Content.MapPath), Content.InstancePath, *FEntityMetaDataSavedRecord::StaticStruct()));
		AddExpectedMessage(TEXT("structured metadata payload"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 0);

		FEntityMetaDataStore Store;
		ScanAndComposeMap(Content.MapPath, ClassMetaData, Store);
		const FEntityMetaDataId InstanceId = Store.FindEntity(Content.InstancePath);
		UTEST_TRUE("After: the instance is in the store", InstanceId.IsSet());
		TestTrue(*FString::Printf(TEXT("After: the instance is flagged MetaDataUnreadable (issues: %s)"), *LexToString(Store.GetEntityIssues(InstanceId))), EnumHasAnyFlags(Store.GetEntityIssues(InstanceId), EIssue::MetaDataUnreadable));
		TestNull(TEXT("After: the half-read record is not kept"), Store.FindMetadata<FEntityMetaDataSavedRecord>(InstanceId));
		const FReads Instance = ReadFromStore(Store, ClassMetaData, Content.InstancePath);
		UTEST_TRUE("After: the instance is read", Instance.bFound);
		for (const TPair<const TCHAR*, const UE::EntityMetaData::Read::FReadResult*>& Reader : { TPair<const TCHAR*, const UE::EntityMetaData::Read::FReadResult*>(TEXT("visualization"), &Instance.Visualization), TPair<const TCHAR*, const UE::EntityMetaData::Read::FReadResult*>(TEXT("mesh path"), &Instance.MeshPath), TPair<const TCHAR*, const UE::EntityMetaData::Read::FReadResult*>(TEXT("materials"), &Instance.Materials), TPair<const TCHAR*, const UE::EntityMetaData::Read::FReadResult*>(TEXT("local transform"), &Instance.LocalTransform), TPair<const TCHAR*, const UE::EntityMetaData::Read::FReadResult*>(TEXT("mesh class"), &Instance.MeshClass) })
		{
			TestEqual(*FString::Printf(TEXT("After: the instance's %s reads Unavailable"), Reader.Key), FString(LexToString(Reader.Value->Status)), FString(LexToString(UE::EntityMetaData::Read::EReadStatus::Unavailable)));
		}

		const FReads Sibling = ReadFromStore(Store, ClassMetaData, Content.SiblingPath);
		UTEST_TRUE("After: the sibling is read", Sibling.bFound);
		TestEqual(TEXT("After: the sibling's visualization still reads Valid"), FString(LexToString(Sibling.Visualization.Status)), FString(LexToString(UE::EntityMetaData::Read::EReadStatus::Valid)));
		TestTrue(*FString::Printf(TEXT("After: the sibling keeps its own sort priority (%s)"), *Sibling.VisualizationOutput), Sibling.VisualizationOutput.Contains(FString::Printf(TEXT("TranslucencySortPriority=%lld"), SiblingSortPriority)));
		return true;
	});

	RunSubCheck(TEXT("Parity.Guards.UnreadableParentLevelPayload"), [&]() -> bool
	{
		UTEST_NOT_NULL("The truck prefab has a generated class", Truck->GeneratedClass.Get());
		// Part of prefab names, which must be Verse identifiers: the short form's "-" is not allowed
		const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8).Replace(TEXT("-"), TEXT("_"));
		const FString PrefabName = FString::Printf(TEXT("Guards_P_%s"), *RunId);
		const FString PrefabPackage = Folder / PrefabName;
		ON_SCOPE_EXIT
		{
			UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
			ClassMetaData->InvalidatePackage(FName(*PrefabPackage));
		};
		UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Truck->GeneratedClass), PrefabName, PrefabPackage);
		UTEST_NOT_NULL("P created", Prefab);
		verse::entity* PrefabRoot = Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());
		verse::mesh_component* PrefabMesh = PrefabRoot != nullptr ? FindComponent<verse::mesh_component>(*PrefabRoot) : nullptr;
		UTEST_NOT_NULL("P's root has a mesh", PrefabMesh);
		SetInt64("TranslucencySortPriority", SiblingSortPriority, *PrefabMesh);
		// A child entity of P's own: the child's record keeps P's package a package with entity metadata once the record of P's root is damaged.
		// A package with no readable record at all reads as a prefab saved without metadata, which is the other way such a level is unknown.
		UE::SceneGraphAPI::CreateEntity(PrefabRoot, verse::entity::StaticClass(), FName(TEXT("Guards_PChild")));
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
		UTEST_TRUE("P saved", UEditorLoadingAndSavingUtils::SavePackages({ Prefab->GetPackage() }, /*bOnlyDirty*/ false));
		const FSoftObjectPath PrefabRootPath(Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject()));

		const FString MapPath = Folder / FString::Printf(TEXT("Guards_Level_%s"), *RunId);
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
		verse::entity* Overriding = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(TEXT("Guards_Overriding")));
		verse::entity* Untouched = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(TEXT("Guards_Untouched")));
		verse::mesh_component* OverridingMesh = Overriding != nullptr ? FindComponent<verse::mesh_component>(*Overriding) : nullptr;
		UTEST_NOT_NULL("Two instances of P placed: the overriding one's mesh", OverridingMesh);
		UTEST_NOT_NULL("Two instances of P placed: the untouched one", Untouched);
		SetInt64("TranslucencySortPriority", InstanceSortPriority, *OverridingMesh);
		const FSoftObjectPath OverridingPath(Overriding);
		const FSoftObjectPath UntouchedPath(Untouched);
		UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

		{
			ClassMetaData->InvalidatePackage(FName(*PrefabPackage));
			FEntityMetaDataStore Store;
			ScanAndComposeMap(MapPath, ClassMetaData, Store);
			const FReads Read = ReadFromStore(Store, ClassMetaData, UntouchedPath);
			UTEST_TRUE("Before: the untouched instance is read", Read.bFound);
			TestTrue(*FString::Printf(TEXT("Before: the untouched instance reads P's sort priority (%s)"), *Read.VisualizationOutput), Read.Visualization.Status == UE::EntityMetaData::Read::EReadStatus::Valid && Read.VisualizationOutput.Contains(FString::Printf(TEXT("TranslucencySortPriority=%lld"), SiblingSortPriority)));
		}

		// Declared after the scope exit above, so P's file is put back before P's package is invalidated
		const FString PrefabFile = FPackageName::LongPackageNameToFilename(PrefabPackage, FPackageName::GetAssetPackageExtension());
		const FScopedFileRestore RestorePrefabFile(*this, PrefabFile);
		UTEST_TRUE("P root's record damaged in P's file", DamagePayload(PrefabFile, FName(*PrefabPackage), PrefabRootPath, *FEntityMetaDataSavedRecord::StaticStruct()));
		AddExpectedMessage(TEXT("structured metadata payload"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 0);
		// P's record unknown, the scan below reports each instance and the 3 entities of P's template under it not usable (BaseUnavailable)
		AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 8);
		ClassMetaData->InvalidatePackage(FName(*PrefabPackage));

		FEntityMetaDataStore Store;
		ScanAndComposeMap(MapPath, ClassMetaData, Store);
		for (const FSoftObjectPath& Path : { OverridingPath, UntouchedPath })
		{
			const FReads Read = ReadFromStore(Store, ClassMetaData, Path);
			const FString What = Path == OverridingPath ? TEXT("the overriding instance") : TEXT("the untouched instance");
			if (!TestTrue(*FString::Printf(TEXT("After: %s is read"), *What), Read.bFound))
			{
				continue;
			}
			TestEqual(*FString::Printf(TEXT("After: %s's visualization reads Unavailable (%s)"), *What, *Read.VisualizationOutput), FString(LexToString(Read.Visualization.Status)), FString(LexToString(UE::EntityMetaData::Read::EReadStatus::Unavailable)));
			TestTrue(*FString::Printf(TEXT("After: %s reads BaseUnavailable (issues: %s)"), *What, *LexToString(Read.Visualization.Issues)), EnumHasAnyFlags(Read.Visualization.Issues, EIssue::BaseUnavailable));
		}
		return true;
	});
	return true;
}

namespace UE::EntityMetaData::Tests::Guards::StoreRules
{
	static const TCHAR* const MapPackage = TEXT("/Game/EntityMetaDataGuardsStoreRules/Map");
	static const TCHAR* const LevelRootPath = TEXT("/Game/EntityMetaDataGuardsStoreRules/Map.Map:PersistentLevel.LevelRoot");
	static const TCHAR* const HolderPath = TEXT("/Game/EntityMetaDataGuardsStoreRules/Map.Map:PersistentLevel.LevelRoot.Holder");
	static const TCHAR* const PlainPath = TEXT("/Game/EntityMetaDataGuardsStoreRules/Map.Map:PersistentLevel.LevelRoot.Plain");
	static const TCHAR* const RemovedTargetPath = TEXT("/Game/EntityMetaDataGuardsStoreRules/P.P_C:Default__P_C.Target");

	static UE::EntityMetaData::FPackageEntity& AddEntity(const FString& InPath, bool bInExternalPackage, bool bInHasExternalChildren, UE::EntityMetaData::FPackageContents& OutContents)
	{
		UE::EntityMetaData::FPackageEntity& Entity = OutContents.Entities.AddDefaulted_GetRef();
		Entity.Path = FSoftObjectPath(InPath);
		Entity.ClassPath = FTopLevelAssetPath(verse::entity::StaticClass());
		Entity.bExternalPackage = bInExternalPackage;
		Entity.bHasExternalChildren = bInHasExternalChildren;
		return Entity;
	}

	static void AddRemoval(const FString& InOwnerPath, UE::EntityMetaData::FPackageContents& OutContents)
	{
		UE::EntityMetaData::FEntityRemovalPlaceholder& Removal = OutContents.RemovalPlaceholders.AddDefaulted_GetRef();
		Removal.Owner = FSoftObjectPath(InOwnerPath);
		Removal.RemovedPath = FSoftObjectPath(RemovedTargetPath);
	}

	/** The world package: the level root, Holder (saving its owned entities in their own packages) and Plain (not). */
	static UE::EntityMetaData::FPackageContents MakeWorld()
	{
		UE::EntityMetaData::FPackageContents World;
		World.PackageName = FName(MapPackage);
		AddEntity(LevelRootPath, false, false, World);
		AddEntity(HolderPath, false, true, World);
		AddEntity(PlainPath, false, false, World);
		return World;
	}
}

/**
 * Which saved packages belong to a world (FEntityMetaDataStore::IsExternalEntityPackage: the scan's rule, which the world metadata also
 * uses to decide whether to apply a saved package). Shown in memory with a store holding a map's level root and two entities under it:
 * Holder, which saves its owned entities in their own packages, and Plain, which does not.
 * - belongs: a package saving an entity outered to Holder (Holder saves its owned entities externally).
 * - belongs: a package holding a removal placeholder of Holder.
 * - does not belong: a package saving an entity outered to Plain, or a removal placeholder of Plain (Plain does not save externally).
 * - does not belong: a package saving an entity outered to an entity the store does not hold.
 * - does not belong: a prefab saved in the folder of the map (its class default object and template entities, none saved externally).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsExternalEntityPackageRuleTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.ExternalEntityPackageRule", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsExternalEntityPackageRuleTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::Guards::StoreRules;

	FEntityMetaDataStore Store;
	Store.ApplyPackage(MakeWorld());

	auto Check = [this, &Store](const TCHAR* What, const FPackageContents& Contents, bool bExpected)
	{
		TestEqual(*FString::Printf(TEXT("%s: %s an external entity package of the world"), What, bExpected ? TEXT("is") : TEXT("is not")), Store.IsExternalEntityPackage(Contents), bExpected);
	};

	FPackageContents HolderChild;
	HolderChild.PackageName = FName(TEXT("/Game/EntityMetaDataGuardsStoreRules/Map/Holder/Kid"));
	AddEntity(FString(HolderPath) + TEXT(".Kid"), true, false, HolderChild);
	Check(TEXT("An entity saved outside its owner Holder"), HolderChild, true);

	FPackageContents HolderPlaceholder;
	HolderPlaceholder.PackageName = FName(TEXT("/Game/EntityMetaDataGuardsStoreRules/Map/Holder/Target_removed"));
	AddRemoval(HolderPath, HolderPlaceholder);
	Check(TEXT("A removal placeholder of Holder"), HolderPlaceholder, true);

	FPackageContents PlainChild;
	PlainChild.PackageName = FName(TEXT("/Game/EntityMetaDataGuardsStoreRules/Map/Plain/Kid"));
	AddEntity(FString(PlainPath) + TEXT(".Kid"), true, false, PlainChild);
	Check(TEXT("An entity saved outside its owner Plain, which does not save its owned entities in their own packages"), PlainChild, false);

	FPackageContents PlainPlaceholder;
	PlainPlaceholder.PackageName = FName(TEXT("/Game/EntityMetaDataGuardsStoreRules/Map/Plain/Target_removed"));
	AddRemoval(PlainPath, PlainPlaceholder);
	Check(TEXT("A removal placeholder of Plain (it counts only while its owner saves its owned entities in their own packages)"), PlainPlaceholder, false);

	FPackageContents UnknownOwnerChild;
	UnknownOwnerChild.PackageName = FName(TEXT("/Game/EntityMetaDataGuardsStoreRules/Map/Gone/Kid"));
	AddEntity(FString(LevelRootPath) + TEXT(".Gone.Kid"), true, false, UnknownOwnerChild);
	Check(TEXT("An entity saved outside an owner the store does not hold"), UnknownOwnerChild, false);

	FPackageContents PrefabInFolder;
	PrefabInFolder.PackageName = FName(TEXT("/Game/EntityMetaDataGuardsStoreRules/Map/P_InFolder"));
	AddEntity(TEXT("/Game/EntityMetaDataGuardsStoreRules/Map/P_InFolder.P_InFolder_C:Default__P_InFolder_C"), false, false, PrefabInFolder);
	AddEntity(TEXT("/Game/EntityMetaDataGuardsStoreRules/Map/P_InFolder.P_InFolder_C:Default__P_InFolder_C.Body"), false, false, PrefabInFolder);
	Check(TEXT("A prefab saved in the folder of the map"), PrefabInFolder, false);
	return true;
}

/**
 * Deleting a removal placeholder package (FEntityMetaDataStore::RemovePackage) brings back the child its owner removed: the owner is announced
 * through OnChanging as updating, in one broadcast, while the store still says the child is removed, and the announcement matches what is then
 * reported changed. Shown in memory with an entity Holder (saving its owned entities in their own packages) and a placeholder package
 * removing Holder's child Target. Then a package holding an entity Owner2 (a child of Holder) and a removal placeholder of Owner2's own:
 * removing that package announces Owner2 as removed only, not as updating (Owner2 itself leaves the store).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsPlaceholderRemovalAnnouncedTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.PlaceholderRemovalAnnouncedFirst", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsPlaceholderRemovalAnnouncedTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::Guards::StoreRules;

	FEntityMetaDataStore Store;
	Store.ApplyPackage(MakeWorld());
	const FName PlaceholderPackage(TEXT("/Game/EntityMetaDataGuardsStoreRules/Map/Holder/Target_removed"));
	FPackageContents Placeholder;
	Placeholder.PackageName = PlaceholderPackage;
	AddRemoval(HolderPath, Placeholder);
	Store.ApplyPackage(Placeholder);
	const FEntityMetaDataId Holder = Store.FindEntity(FSoftObjectPath(HolderPath));
	UTEST_TRUE("Holder is in the store", Holder.IsSet());
	auto IsTargetRemoved = [Holder](const FEntityMetaDataStore& InStore)
	{
		const TArray<FSoftObjectPath>* Removed = InStore.FindRemovalPlaceholderPaths(Holder);
		return Removed != nullptr && Removed->Contains(FSoftObjectPath(RemovedTargetPath));
	};
	UTEST_TRUE("The placeholder removes Target", IsTargetRemoved(Store));

	int32 NumBroadcasts = 0;
	FEntityMetaDataPendingChanges Announced;
	bool bRemovedWhenAnnounced = false;
	Store.OnChanging().AddLambda([&NumBroadcasts, &Announced, &bRemovedWhenAnnounced, &IsTargetRemoved](const FEntityMetaDataStore& InStore, const FEntityMetaDataPendingChanges& Pending)
	{
		++NumBroadcasts;
		Announced = Pending;
		bRemovedWhenAnnounced = IsTargetRemoved(InStore);
	});
	FEntityMetaDataChanges Changes;
	Store.RemovePackage(PlaceholderPackage, &Changes);
	TestEqual(TEXT("One announcement"), NumBroadcasts, 1);
	TestEqual(TEXT("Holder announced as updating"), Announced.Updating, TArray<FEntityMetaDataId>{ Holder });
	TestTrue(TEXT("Listeners still read Target removed"), bRemovedWhenAnnounced);
	TestEqual(TEXT("The announcement matches what happened: updated"), Changes.Updated, Announced.Updating);
	TestFalse(TEXT("Target is back once the placeholder package is removed"), IsTargetRemoved(Store));

	// A package holding the owner itself: the owner leaves, announced as removed only
	FPackageContents OwnerPackage;
	OwnerPackage.PackageName = FName(TEXT("/Game/EntityMetaDataGuardsStoreRules/Map/Holder/Owner2"));
	AddEntity(FString(HolderPath) + TEXT(".Owner2"), true, true, OwnerPackage);
	AddRemoval(FString(HolderPath) + TEXT(".Owner2"), OwnerPackage);
	Store.ApplyPackage(OwnerPackage);
	const FEntityMetaDataId Owner2 = Store.FindEntity(FSoftObjectPath(FString(HolderPath) + TEXT(".Owner2")));
	UTEST_TRUE("Owner2 is in the store", Owner2.IsSet());
	NumBroadcasts = 0;
	Announced = FEntityMetaDataPendingChanges();
	FEntityMetaDataChanges OwnerChanges;
	Store.RemovePackage(OwnerPackage.PackageName, &OwnerChanges);
	TestEqual(TEXT("Owner2's package: one announcement"), NumBroadcasts, 1);
	TestEqual(TEXT("Owner2 announced as removed"), Announced.Removing, TArray<FEntityMetaDataId>{ Owner2 });
	TestFalse(TEXT("Owner2 not announced as updating"), Announced.Updating.Contains(Owner2));
	TestEqual(TEXT("The announcement matches what happened: removed"), OwnerChanges.Removed, Announced.Removing);
	TestEqual(TEXT("The announcement matches what happened: updated"), OwnerChanges.Updated, Announced.Updating);
	return true;
}

/**
 * The tests save only the packages they created (Tests::Utils::SaveOwnedDirtyPackages): a package of other content left dirty in
 * memory, such as a shared fixture a failed test edited, is never written. Shown with two prefabs saved in two folders, standing in for a
 * test's own content and a fixture, both dirty again, then saved for the test's folder only: the test's prefab is written, while the
 * fixture's file keeps its bytes and the fixture stays dirty in memory.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsTestSavesOnlyOwnedPackagesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.TestSavesOnlyOwnedPackages", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsTestSavesOnlyOwnedPackagesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GuardsOwnedSave"));
	const FString Folder = TestContent.GetPackagePath();
	const FString OwnFolder = Folder / TEXT("Own");
	const FString FixtureFolder = Folder / TEXT("Fixture");
	TStrongObjectPtr<UEntityPrefab> Own(UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("OS_Own"), OwnFolder / TEXT("OS_Own")));
	TStrongObjectPtr<UEntityPrefab> Fixture(UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("OS_Fixture"), FixtureFolder / TEXT("OS_Fixture")));
	ON_SCOPE_EXIT
	{
		if (Fixture.IsValid())
		{
			Fixture->GetPackage()->SetDirtyFlag(false);
		}
		Own.Reset();
		Fixture.Reset();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};
	UTEST_TRUE("Both prefabs made", Own.IsValid() && Fixture.IsValid());
	UTEST_TRUE("The test's prefab saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Own));
	UTEST_TRUE("The fixture saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Fixture));

	const FString FixtureFile = FPackageName::LongPackageNameToFilename(Fixture->GetPackage()->GetName(), FPackageName::GetAssetPackageExtension());
	TArray<uint8> FixtureBytesBefore;
	UTEST_TRUE("The fixture's file read", FFileHelper::LoadFileToArray(FixtureBytesBefore, *FixtureFile));

	TSet<FString> Saved;
	const FDelegateHandle Handle = UPackage::PackageSavedWithContextEvent.AddLambda([&Saved](const FString& Filename, UPackage* Package, FObjectPostSaveContext Context)
	{
		Saved.Add(Package->GetName());
	});
	Own->GetPackage()->MarkPackageDirty();
	Fixture->GetPackage()->MarkPackageDirty();
	const bool bSaved = UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ OwnFolder }, /*bSaveMapPackages*/ true);
	UPackage::PackageSavedWithContextEvent.Remove(Handle);

	TestTrue(TEXT("The save succeeded"), bSaved);
	TestTrue(TEXT("The test's dirty prefab was saved"), Saved.Contains(Own->GetPackage()->GetName()));
	TestFalse(TEXT("The dirty fixture was not saved"), Saved.Contains(Fixture->GetPackage()->GetName()));
	TestTrue(TEXT("The fixture is still dirty in memory"), Fixture->GetPackage()->IsDirty());
	TArray<uint8> FixtureBytesAfter;
	TestTrue(TEXT("The fixture's file read again"), FFileHelper::LoadFileToArray(FixtureBytesAfter, *FixtureFile));
	TestTrue(TEXT("The fixture's file is unchanged"), FixtureBytesAfter == FixtureBytesBefore);
	return true;
}

/**
 * A package file that does not exist reads as a failure, cleanly: ReadPackageContents and ScanPackageMetaData return false, warn that the file
 * could not be opened, read no package and leave the contents and the store empty.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsMissingFileTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.MissingFileReadFails", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsMissingFileTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	const FName PackageName(TEXT("/Game/EntityMetaDataGuardsMissingFile/NoSuchPackage"));
	const FString Filename = FPackageName::LongPackageNameToFilename(PackageName.ToString(), FPackageName::GetAssetPackageExtension());
	UTEST_FALSE("The file does not exist", IFileManager::Get().FileExists(*Filename));
	AddExpectedMessagePlain(TEXT("Could not open"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);

	FPackageContents Contents;
	FScanResult ReadResult;
	TestFalse(TEXT("Reading a missing file fails"), ReadPackageContents(Filename, PackageName, FScanOptions(), Contents, &ReadResult));
	TestEqual(TEXT("No package was read"), ReadResult.NumPackagesRead, 0);
	TestTrue(TEXT("The contents are empty"), Contents.Entities.IsEmpty() && Contents.RemovalPlaceholders.IsEmpty());

	FEntityMetaDataStore Store;
	FScanResult ScanResult;
	TestFalse(TEXT("Scanning a missing file fails"), ScanPackageMetaData(Filename, PackageName, FScanOptions(), Store, &ScanResult));
	TestFalse(TEXT("The scan says the package was not read"), ScanResult.bRootPackageRead);
	TestEqual(TEXT("The scan read no package"), ScanResult.NumPackagesRead, 0);
	TestEqual(TEXT("The store is empty"), Store.Num(), 0);
	return true;
}

/**
 * The unresolved references of a metadata struct are part of what was read (the path of an object not in memory, kept with it): applying
 * the same value with a reference that now names another object is a change, with the new path kept; applying it again is not. Shown in memory
 * on one entity. The test guards that the paths themselves are compared, not only their number (else no change is seen and the old path
 * kept).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsUnresolvedPathsComparedTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.UnresolvedPathsCompared", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsUnresolvedPathsComparedTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::Guards::StoreRules;

	const FSoftObjectPath PathA(TEXT("/Game/EntityMetaDataGuardsStoreRules/A.A"));
	const FSoftObjectPath PathB(TEXT("/Game/EntityMetaDataGuardsStoreRules/B.B"));
	auto MakeWorldWith = [](const FSoftObjectPath& Unresolved)
	{
		FPackageContents World = MakeWorld();
		FPackageMetadataStruct& MetadataStruct = World.Entities[2].Metadata.AddDefaulted_GetRef();
		MetadataStruct.Value = FInstancedStruct::Make(FVector(1.0, 2.0, 3.0));
		MetadataStruct.UnresolvedObjectPaths.Add(Unresolved);
		return World;
	};

	FEntityMetaDataStore Store;
	Store.ApplyPackage(MakeWorldWith(PathA));
	const FEntityMetaDataId Plain = Store.FindEntity(FSoftObjectPath(PlainPath));
	UTEST_TRUE("The entity is in the store", Plain.IsSet());

	FEntityMetaDataChanges Changes;
	Store.ApplyPackage(MakeWorldWith(PathB), &Changes);
	TestTrue(TEXT("The same value with a reference naming another object is a change"), Changes.Updated.Contains(Plain));
	TArray<FSoftObjectPath> Paths;
	Store.GetUnresolvedObjectPaths(Plain, TBaseStructure<FVector>::Get(), Paths);
	TestTrue(TEXT("The new path is kept"), Paths.Num() == 1 && Paths[0] == PathB);

	FEntityMetaDataChanges Again;
	Store.ApplyPackage(MakeWorldWith(PathB), &Again);
	TestFalse(TEXT("Applied again unchanged: no change"), Again.Updated.Contains(Plain));
	return true;
}

/**
 * A prefab whose own file cannot be read while its folder can (its root saves its children in their own packages) is cached Unreadable, with
 * its Warning, not as a package without a class default object: the scan reports success only when the package itself was read
 * (FScanResult::bRootPackageRead), whatever the packages of its folder gave (counting any package read as success, the prefab would read
 * NoClassDefaultObject).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGuardsUnreadablePrefabWithFolderTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.Guards.UnreadablePrefabWithFolder", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGuardsUnreadablePrefabWithFolderTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GuardsUnreadablePrefab"));
	const FString Folder = TestContent.GetPackagePath();
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const FString PPackage = Folder / TEXT("Unreadable_P");
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		ClassMetaData->InvalidatePackage(FName(*PPackage));
	};

	UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Unreadable_P"), PPackage);
	UTEST_NOT_NULL("P created", P);
	verse::entity* PRoot = Cast<verse::entity>(P->GeneratedClass->GetDefaultObject());
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(PRoot, true);
	verse::entity* X = UE::SceneGraphAPI::CreateEntity(PRoot, verse::entity::StaticClass(), FName(TEXT("X")));
	UTEST_NOT_NULL("P's X", X);
	FKismetEditorUtilities::CompileBlueprint(P, EBlueprintCompileOptions::SkipSave);
	TArray<UPackage*> Packages = { P->GetPackage() };
	for (TObjectIterator<UPackage> It; It; ++It)
	{
		if (*It != P->GetPackage() && It->IsDirty() && It->GetName().StartsWith(PPackage + TEXT("/")))
		{
			Packages.Add(*It);
		}
	}
	UTEST_TRUE("P's X saved in its own package", Packages.Num() > 1);
	// The asset registry reports the file of X's package, which the save wrote, as modified on disk after the package was marked deleted in
	// the editor (its last asset deleted, FAssetRegistryModule::AssetDeleted); the directory watcher decides when it sees the file, so any number
	AddExpectedMessagePlain(TEXT("package was marked as deleted in editor, but has been modified on disk"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	UTEST_TRUE("P saved", UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ false));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	const FTopLevelAssetPath ClassPath(P->GeneratedClass);
	UTEST_NOT_NULL("Readable: P's metadata", ClassMetaData->FindOrLoad(ClassPath));

	// P's own file overwritten with bytes that are no package; its folder stays readable
	FString Filename;
	UTEST_TRUE("P's file", FPackageName::TryConvertLongPackageNameToFilename(PPackage, Filename, FPackageName::GetAssetPackageExtension()));
	ResetLoaders(P->GetPackage());
	const TArray<uint8> NotAPackage = { 0, 0, 0, 0, 0, 0, 0, 0 };
	UTEST_TRUE("P's file made unreadable", FFileHelper::SaveArrayToFile(NotAPackage, *Filename));
	AddExpectedMessage(TEXT("could not be read; the readers return Unavailable for the instances of"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
	AddExpectedMessage(TEXT("as a package"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	// The asset registry reports the file it now finds damaged
	AddExpectedError(TEXT("Package is unloadable"), EAutomationExpectedErrorFlags::Contains, -1);
	AddExpectedMessage(TEXT("Failed to read package file summary"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	ClassMetaData->InvalidatePackage(FName(*PPackage));
	TestNull(TEXT("Unreadable: no metadata"), ClassMetaData->FindOrLoad(ClassPath));
	TestEqual(TEXT("Unreadable: the state is Unreadable"), uint8(ClassMetaData->GetPackageState(ClassPath)), uint8(UE::EntityMetaData::EEntityClassPackageState::Unreadable));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
