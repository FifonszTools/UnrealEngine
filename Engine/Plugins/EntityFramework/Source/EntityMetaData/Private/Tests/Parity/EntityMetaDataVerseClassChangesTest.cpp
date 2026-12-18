// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "Engine/World.h"
#include "EntityClassMetaData.h"
#include "EntityMetaDataPackageScan.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Read/EntityMetaDataResolvedEntityTreePrivate.h"
#include "EntityMetaDataStore.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "Read/EntityMetaDataNodeReadersPrivate.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "SceneGraphUtil.h"
#include "UObject/Package.h"
#include "UObject/PropertyBagRepository.h"
#include "UObject/UObjectIterator.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Entity.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "EntityWorldMetaData.h"
#include "MeshEntityComponent.h"
#include "Misc/ScopeExit.h"
#include "SolBuildResults.h"
#include "SolarisLoadCompilerModule.h"

namespace UE::EntityMetaData::Tests::VerseClassDeleted
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;

/** The name of the truck prefab the probe prefab derives from (MakeTruckPrefab), made in the run's content folder. */
static const TCHAR* const BasePrefabName = TEXT("VCD_Truck");
static const TCHAR* const ProbePrefabName = TEXT("VCD_Prefab");
static const TCHAR* const ProbeMapName = TEXT("VCD_Map");
static const TCHAR* const ProbeMapExtName = TEXT("VCD_MapExt");
static const TCHAR* const InstanceName = TEXT("VCD_Instance");
static const TCHAR* const PlainName = TEXT("VCD_Plain");
static const TCHAR* const InstanceExtName = TEXT("VCD_InstanceExt");
static const TCHAR* const PlainExtName = TEXT("VCD_PlainExt");
static const TCHAR* const ComponentClassName = TEXT("entity_metadata_deleted_component");
static const TCHAR* const EntityClassName = TEXT("entity_metadata_deleted_entity");
static const TCHAR* const InheritedChildName = TEXT("DeletedClassChild");
static const TCHAR* const OwnChildName = TEXT("DeletedClassOwnChild");

/** The run's content folder (UE::EntityMetaData::Tests::FScopedTestContentFolder), set by the test for its duration. */
static FString GProbeFolder;

static FString ProbeFolder()
{
	return GProbeFolder;
}

static FString ProbePrefabPackage()
{
	return ProbeFolder() / ProbePrefabName;
}

static FString ProbeMapPackage()
{
	return ProbeFolder() / ProbeMapName;
}

/** The map holding the entities that save their children in their own packages, apart from the others: see the Check step. */
static FString ProbeMapExtPackage()
{
	return ProbeFolder() / ProbeMapExtName;
}

/** The Verse file holding the two classes the probe deletes, in the VerseContent plugin. */
static FString VerseFile()
{
	return FPaths::Combine(FPaths::ProjectPluginsDir(), TEXT("VerseContent/Content/EntityMetaDataVerseClassDeleted"), FString(ComponentClassName) + TEXT(".verse"));
}

static FString VerseSource()
{
	return FString::Printf(TEXT("using { /Verse.org/SceneGraph }\nusing { /Verse.org/Simulation }\n\n# Test classes of ManualOnly.EntityMetaData.Parity.VerseClassDeleted (written and deleted by the test)\n%s<public> := class<final_super>(component):\n    @editable\n    var Speed<public> : float = 1.0\n\n%s<public> := class(entity):\n"), ComponentClassName, EntityClassName);
}

/** The live class of that name, if any; Verse prefixes the content subfolder ("<Folder>-<name>"). */
static UClass* FindLiveClass(const FString& InName)
{
	return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(InName, /*bInExactNameToo*/ true);
}

/**
 * Record rules for the probe's component, so that the component's values are recorded as a recorded component's are. Registered into
 * InOutRules, for as long as the test keeps InOutRules; nothing when InOutRules holds them already.
 */
static void RegisterProbeComponentRules(UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules& InOutRules)
{
	if (InOutRules.IsRegistered())
	{
		return;
	}
	InOutRules = UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules([]() -> const UClass* { return FindLiveClass(ComponentClassName); }, [](const UObject&)
	{
		UE::EntityMetaData::Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject& Object, const FProperty& Property)
		{
			return Property.GetOwnerClass() == Object.GetClass() && Property.HasAnyPropertyFlags(CPF_Edit);
		};
		return RecordRules;
	});
}

static verse::entity* FindLevelChild(UWorld& InWorld, const TCHAR* InBaseName)
{
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	ALevelEntity* LevelActor = ALevelEntity::GetOrCreateLevelEntityActor(InWorld.PersistentLevel);
	if (LevelActor == nullptr)
	{
		return nullptr;
	}
	verse::entity* LevelRoot = LevelActor->GetLevelEntity();
	for (TNonNullPtr<verse::entity> Child : LevelRoot->GetEntities())
	{
		if (BaseNameOf(Child->GetFName()) == FName(InBaseName))
		{
			return Child;
		}
	}
	return nullptr;
}

/** An entity's components (class and base name) and children (base name), sorted, as text. */
static FString Describe(TArray<FString> InComponents, TArray<FString> InChildren)
{
	InComponents.Sort();
	InChildren.Sort();
	return FString::Printf(TEXT("components [%s], children [%s]"), *FString::Join(InComponents, TEXT(", ")), *FString::Join(InChildren, TEXT(", ")));
}

static FString ObserveLive(const verse::entity& InEntity)
{
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	TArray<FString> Components;
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		Components.Add(FString::Printf(TEXT("%s %s"), *Component->GetClass()->GetName(), *BaseNameOf(Component->GetFName()).ToString()));
	}
	TArray<FString> Children;
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		Children.Add(BaseNameOf(Child->GetFName()).ToString());
	}
	return Describe(MoveTemp(Components), MoveTemp(Children));
}

static FString ObserveMetaData(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InEntity)
{
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	TArray<FString> Components;
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	if (const FEntityMetaDataComposedRecord* Record = UE::EntityMetaData::Read::FindComposedRecord(InTree, InEntity))
	{
		TArray<TPair<FName, FTopLevelAssetPath>> Classes;
		Read::GetComponentClasses(*Record, Classes);
		for (const TPair<FName, FTopLevelAssetPath>& Component : Classes)
		{
			Components.Add(FString::Printf(TEXT("%s %s"), *Component.Value.GetAssetName().ToString(), *BaseNameOf(Component.Key).ToString()));
		}
		// A component loading keeps with a placeholder class, which has the name of the class that is gone: listed as loading lists it
		for (const FEntityMetaDataUncomposedComponent& Uncomposed : Record->UncomposedComponents)
		{
			if (Uncomposed.bPlaceholderClass)
			{
				Components.Add(FString::Printf(TEXT("%s %s"), *Uncomposed.ClassPath.GetAssetName().ToString(), *BaseNameOf(Uncomposed.Name).ToString()));
			}
		}
	}
	TArray<FString> Children;
	InTree.ForEachChild(InEntity, [&InTree, &Children](Read::FResolvedEntityId Child)
	{
		Children.Add(BaseNameOf(InTree.GetName(Child)).ToString());
	});
	return Describe(MoveTemp(Components), MoveTemp(Children));
}

/** What the metadata says of one of the probe's entities (ObserveMapsMetaData). */
struct FMetaDataObservation
{
	/** The entity's components and children (ObserveMetaData). */
	FString Description;

	/** The entity's issues in the store. */
	UE::EntityMetaData::EIssue Issues = UE::EntityMetaData::EIssue::None;

	/** The entity's composed record keeps a component of the probe's component class unresolved, with a placeholder class once loaded. */
	bool bHasPlaceholderComponent = false;

	/** That component's read (Read::Private::GetComponentReadResult), when bHasPlaceholderComponent. */
	UE::EntityMetaData::Read::FReadResult PlaceholderComponentRead;

	/** The entity's component classes read (Read::GetComponentClasses). */
	UE::EntityMetaData::Read::FReadResult ClassesRead;

	/** The issues in the store of each of the entity's children of the deleted entity class (DeletedClassChild, DeletedClassOwnChild), by base name. */
	TMap<FName, UE::EntityMetaData::EIssue> DeletedClassChildIssues;
};

/**
 * Reads the metadata of the maps InMapPackages without loading them (a scan of each map's package, composed) and observes the probe's four
 * entities into OutObservations, by base name; logs each observation and the records of the children of the probe's entity class with InTag.
 */
static void ObserveMapsMetaData(FAutomationTestBase& InTest, const TCHAR* InTag, TConstArrayView<FString> InMapPackages, TMap<FName, FMetaDataObservation>& OutObservations)
{
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	if (!InTest.TestNotNull(TEXT("Class metadata"), ClassMetaData))
	{
		return;
	}
	for (const FString& MapPackageName : InMapPackages)
	{
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		FScanResult ScanResult;
		if (!InTest.TestTrue(*FString::Printf(TEXT("The metadata of '%s' was read"), *MapPackageName), ScanPackageMetaData(FPackageName::LongPackageNameToFilename(MapPackageName, FPackageName::GetMapPackageExtension()), FName(*MapPackageName), Options, Store, &ScanResult)))
		{
			continue;
		}
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const FMetaDataUseScope UseScope;
		Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
		{
			const FName Base = BaseNameOf(Tree->GetName(Entity));
			const FEntityMetaDataId StoreEntityId = Tree->GetStoreEntityId(Entity);
			if (Base != FName(InstanceName) && Base != FName(PlainName) && Base != FName(InstanceExtName) && Base != FName(PlainExtName))
			{
				return;
			}
			FMetaDataObservation& Observation = OutObservations.Add(Base);
			Observation.Description = ObserveMetaData(*Tree, Entity);
			Observation.Issues = StoreEntityId.IsSet() ? Store.GetEntityIssues(StoreEntityId) : EIssue::None;
			Tree->ForEachChild(Entity, [&Tree, &Store, &Observation](Read::FResolvedEntityId Child)
			{
				const FName ChildBase = BaseNameOf(Tree->GetName(Child));
				const FEntityMetaDataId ChildStoreEntityId = Tree->GetStoreEntityId(Child);
				if ((ChildBase == FName(InheritedChildName) || ChildBase == FName(OwnChildName)) && ChildStoreEntityId.IsSet())
				{
					Observation.DeletedClassChildIssues.Add(ChildBase, Store.GetEntityIssues(ChildStoreEntityId));
				}
			});
			TArray<TPair<FName, FTopLevelAssetPath>> Classes;
			Observation.ClassesRead = Read::GetComponentClasses(*Tree, Entity, Classes);
			const FEntityMetaDataComposedRecord* Record = Read::FindComposedRecord(*Tree, Entity);
			const FEntityMetaDataUncomposedComponent* Placeholder = Record != nullptr ? Record->UncomposedComponents.FindByPredicate([](const FEntityMetaDataUncomposedComponent& Entry)
			{
				return Entry.bPlaceholderClass && Entry.ClassPath.GetAssetName().ToString().EndsWith(ComponentClassName);
			}) : nullptr;
			Compose::Private::FPrefabInheritanceChain Chain;
			if (Placeholder != nullptr && Read::Private::MakeNodeChain(*Tree, Entity, Chain))
			{
				Observation.bHasPlaceholderComponent = true;
				Observation.PlaceholderComponentRead = Read::Private::GetComponentReadResult(Chain, ClassMetaData, Placeholder->Name);
			}
			UE_LOGF(LogTemp, Display, "[%ls] metadata %ls: issues %ls: %ls (placeholder component: %ls, read %ls, issues %ls)", InTag, *Base.ToString(), StoreEntityId.IsSet() ? *LexToString(Observation.Issues) : TEXT("(no record)"), *Observation.Description, Observation.bHasPlaceholderComponent ? TEXT("yes") : TEXT("no"), Read::LexToString(Observation.PlaceholderComponentRead.Status), *LexToString(Observation.PlaceholderComponentRead.Issues));
		});
		Store.ForEachEntity([&Store, InTag](FEntityMetaDataId Id)
		{
			const FName Base = BaseNameOf(Store.GetRecord(Id).Name);
			if (Base == FName(InheritedChildName) || Base == FName(OwnChildName))
			{
				UE_LOGF(LogTemp, Display, "[%ls] metadata record %ls: class %ls, issues %ls", InTag, *Store.GetEntityPath(Id).ToString(), *Store.GetClassPath(Id).ToString(), *LexToString(Store.GetEntityIssues(Id)));
			}
		});
	}
}

/**
 * Checks the metadata of InName (InObservation) against what loading does with instance data object placeholders on: the component of the
 * deleted class is kept unresolved with a placeholder class, its read is Unavailable and flagged PlaceholderClass, and the component classes
 * read Stale with the same flag (the list cannot say what the placeholder is). The entity itself stays usable.
 */
static void CheckPlaceholderComponent(FAutomationTestBase& InTest, const TCHAR* InName, const FMetaDataObservation& InObservation)
{
	using namespace UE::EntityMetaData;
	if (!InTest.TestTrue(FString::Printf(TEXT("Metadata with placeholders: '%s' keeps the component of the deleted class, unresolved, with a placeholder class"), InName), InObservation.bHasPlaceholderComponent))
	{
		return;
	}
	InTest.TestTrue(FString::Printf(TEXT("Metadata with placeholders: '%s''s component of the deleted class reads Unavailable, flagged PlaceholderClass (status %s, issues %s)"), InName, Read::LexToString(InObservation.PlaceholderComponentRead.Status), *LexToString(InObservation.PlaceholderComponentRead.Issues)), InObservation.PlaceholderComponentRead.Status == Read::EReadStatus::Unavailable && EnumHasAnyFlags(InObservation.PlaceholderComponentRead.Issues, EIssue::PlaceholderClass));
	InTest.TestTrue(FString::Printf(TEXT("Metadata with placeholders: '%s''s component classes read Stale, flagged PlaceholderClass (status %s, issues %s)"), InName, Read::LexToString(InObservation.ClassesRead.Status), *LexToString(InObservation.ClassesRead.Issues)), InObservation.ClassesRead.Status == Read::EReadStatus::Stale && EnumHasAnyFlags(InObservation.ClassesRead.Issues, EIssue::PlaceholderClass));
}

} // namespace UE::EntityMetaData::Tests::VerseClassDeleted

/** The steps of Parity.VerseClassDeleted. */
class FEntityMetaDataVerseClassDeletedTestBase : public FAutomationTestBase
{
public:
	FEntityMetaDataVerseClassDeletedTestBase(const FString& InName, const bool bInComplexTask)
		: FAutomationTestBase(InName, bInComplexTask)
	{
	}

protected:
	/** Writes the probe's Verse file (Write, see Parity.VerseClassDeleted). */
	bool Write();

	/** Makes the probe's prefab and maps with the probe's classes (Author). */
	bool Author();

	/**
	 * Reads the maps' metadata without loading them, loads them, and compares both observations of every entity (Check); InMode present,
	 * deleted, or deleted-ido (the classes deleted, instance data object placeholders on).
	 */
	bool CheckAgainstLoading(const FString& InMode);

	/**
	 * Reads the maps' metadata without loading the maps, the classes deleted, and checks the metadata against what loading was measured to do;
	 * InMode deleted or deleted-ido.
	 */
	bool CheckMetaDataPinned(const FString& InMode);

	/**
	 * Write, a Verse build, Author, then Check with the classes present, then the Verse file deleted, a Verse build, and CheckDeleted in mode
	 * deleted, then again in mode deleted-ido with instance data object placeholders on (IDO.Enable, IDO.Placeholder.Enable and their feature
	 * IDO.Placeholder.Feature.ReplaceMissingTypeImportsOnLoad); the session is reset between two of these as a new editor process would
	 * start (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep). The Verse file is gone at the end, its classes with it.
	 */
	bool RunSteps();

	/**
	 * CheckMetaDataPinned (its events in the context PinnedVerseClassDeleted), the session reset as InReset says, then CheckAgainstLoading;
	 * InMode deleted or deleted-ido.
	 */
	bool CheckDeleted(const FString& InMode, const UE::EntityMetaData::Tests::Utils::FSessionResetSpec& InReset);

	/** The probe component's record rules, registered by the first step that records (Author) and removed when RunSteps returns. */
	UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules ProbeRules;
};

/**
 * Metadata matches loading for components and child entities whose Verse class was deleted. The test runs its steps in one session, each
 * step started as a new editor process would start: the session reset between two steps
 * (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep), and a Verse build where a new process would compile the Verse file.
 *
 * The steps:
 * - Write writes a Verse file into the VerseContent plugin, with a component class entity_metadata_deleted_component (final_super, one editable field
 *   Speed) and an entity class entity_metadata_deleted_entity; Verse is then built as at the next start.
 * - Author makes the truck prefab VCD_Truck (MakeTruckPrefab) and a prefab VCD_Prefab derived from VCD_Truck that adds an
 *   entity_metadata_deleted_component (Speed set) and a child entity DeletedClassChild of class entity_metadata_deleted_entity. In a map VCD_Map,
 *   Author places VCD_Instance, an instance of VCD_Prefab that sets the inherited component's Speed, and VCD_Plain, a plain entity with its own
 *   entity_metadata_deleted_component and a child DeletedClassOwnChild of class entity_metadata_deleted_entity.
 * - Author also makes a second map VCD_MapExt with two entities that save their children in their own packages: VCD_InstanceExt, an
 *   instance of VCD_Prefab that adds a child DeletedClassOwnChild, and VCD_PlainExt, a plain entity with a child DeletedClassOwnChild and
 *   a plain child KeptChild.
 * - Check runs with the Verse file present, then again after the test deletes the Verse file and builds Verse: the classes exist, then do
 *   not. Check reads the maps' metadata without loading the maps, loads the maps' packages, and compares both observations of every
 *   entity (components and children with their classes), logged with a [VerseClassDeleted] prefix.
 *
 * Expected with the classes deleted: loading drops every component and child entity whose class is gone, inherited or own
 * (entity::Initialize removes invalid components; a child of a missing class is not created), and the entities themselves load as usual.
 * The metadata leaves out the same components and children, and leaves the entities usable.
 *
 * Mode deleted-ido, the classes deleted with instance data object placeholders on: loading keeps every such component and child entity,
 * with a placeholder class of the same name (KEB_MissingClassObjectDroppedOnLoad). The metadata keeps the component unresolved: its read is
 * Unavailable, flagged PlaceholderClass, never a value; the child entities are flagged PlaceholderClass; the entities stay usable. Check also
 * reads the metadata of VCD_Map again once the map is loaded, the placeholder classes then in memory, and expects the same.
 *
 * With the classes deleted, in both modes, the maps' metadata is first read without loading them and checked against what loading was
 * measured to do (CheckMetaDataPinned, its events in the context PinnedVerseClassDeleted): every entity listed and usable, none with a
 * component or a child of the deleted classes; in mode deleted-ido, each with them, the component unresolved with a placeholder class. That
 * check loads nothing, so it also covers VCD_MapExt in full, and it still reports when loading the maps fails.
 *
 * Edge case: with the classes deleted, loading VCD_MapExt crashes the editor (an ensure in UObject::ConditionalPostLoad, "World ... still
 * has RF_NeedLoad", from the recursive flush of FExternalObjectsOverrideHelper::Flush, then a fatal error). VCD_MapExt is not loaded then;
 * the map's metadata is checked against the expected rule alone.
 * @todo_sg_metadata raise this suspected engine crash with the external objects owners
 *
 * Content lives in a folder of its own per run (FScopedTestContentFolder), deleted at the end; the Verse file in the VerseContent plugin.
 * Not checked where the plugins the truck content uses are not enabled (HasTruckContentPlugins).
 */
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FEntityMetaDataVerseClassDeletedTest, FEntityMetaDataVerseClassDeletedTestBase, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.VerseClassDeleted", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataVerseClassDeletedTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	return RunSteps();
}

bool FEntityMetaDataVerseClassDeletedTestBase::Write()
{
	using namespace UE::EntityMetaData::Tests::VerseClassDeleted;

	// A file an earlier run left (an editor that crashed or was ended) is deleted before the write
	IFileManager::Get().DeleteDirectory(*FPaths::GetPath(VerseFile()), /*RequireExists*/ false, /*Tree*/ true);
	UTEST_TRUE("Verse source written", FFileHelper::SaveStringToFile(VerseSource(), *VerseFile()));
	UE_LOGF(LogTemp, Display, "[VerseClassDeleted] write: %ls", *FPaths::ConvertRelativePathToFull(VerseFile()));
	return true;
}

bool FEntityMetaDataVerseClassDeletedTestBase::Author()
{
	using namespace UE::EntityMetaData::Tests::VerseClassDeleted;
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);

	RegisterProbeComponentRules(ProbeRules);
	const UEntityPrefab* BasePrefab = UE::EntityMetaData::Tests::Content::MakeTruckPrefab(*this, ProbeFolder(), BasePrefabName);
	UTEST_NOT_NULL("Base prefab (the truck prefab)", BasePrefab);
	// Looked up after the truck prefab is made: the first truck prefab of a session saves the session's material, whose Verse build replaces
	// every Verse class, the probe's included, so a class found before that build would be a replaced one
	UClass* ComponentClass = FindLiveClass(ComponentClassName);
	UClass* EntityClass = FindLiveClass(EntityClassName);
	UTEST_NOT_NULL("The probe's component class was compiled at startup", ComponentClass);
	UTEST_NOT_NULL("The probe's entity class was compiled at startup", EntityClass);

	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(BasePrefab->GeneratedClass), ProbePrefabName, ProbePrefabPackage());
	UTEST_NOT_NULL("Probe prefab created", Prefab);
	verse::entity* PrefabRoot = Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());
	UTEST_NOT_NULL("Probe prefab root", PrefabRoot);
	verse::component* PrefabComponent = UE::SceneGraphAPI::CreateComponent(PrefabRoot, TSubclassOf<verse::component>(ComponentClass));
	UTEST_NOT_NULL("The prefab adds the probe's component", PrefabComponent);
	SetDouble("Speed", 3.0, *PrefabComponent);
	UE::SceneGraphAPI::CreateEntity(PrefabRoot, TSubclassOf<verse::entity>(EntityClass), FName(InheritedChildName));
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	UTEST_TRUE("Probe prefab saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));

	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, ProbeMapPackage()));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();

	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(InstanceName));
	UTEST_NOT_NULL("Instance placed", Instance);
	verse::component* InheritedComponent = nullptr;
	for (TNonNullPtr<verse::component> Component : Instance->GetComponents())
	{
		if (Component->GetClass() == ComponentClass)
		{
			InheritedComponent = Component;
		}
	}
	UTEST_NOT_NULL("The instance inherits the probe's component", InheritedComponent);
	SetDouble("Speed", 7.0, *InheritedComponent);

	verse::entity* Plain = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot).SetEntityName(PlainName));
	UTEST_NOT_NULL("Plain entity placed", Plain);
	verse::component* OwnComponent = UE::SceneGraphAPI::CreateComponent(Plain, TSubclassOf<verse::component>(ComponentClass));
	UTEST_NOT_NULL("The plain entity adds the probe's component", OwnComponent);
	SetDouble("Speed", 4.0, *OwnComponent);
	UE::SceneGraphAPI::CreateEntity(Plain, TSubclassOf<verse::entity>(EntityClass), FName(OwnChildName));

	UTEST_TRUE("Map and prefab saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
	UE_LOGF(LogTemp, Display, "[VerseClassDeleted] author: instance: %ls", *ObserveLive(*Instance));
	UE_LOGF(LogTemp, Display, "[VerseClassDeleted] author: plain: %ls", *ObserveLive(*Plain));

	// The same two with their children saved in their own packages, in a map of their own: the instance also adds a child of the class
	World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("External map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, ProbeMapExtPackage()));
	World = GEditor->GetEditorWorldContext().World();
	LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* InstanceExt = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(InstanceExtName));
	UTEST_NOT_NULL("Externalized instance placed", InstanceExt);
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(InstanceExt, true);
	UE::SceneGraphAPI::CreateEntity(InstanceExt, TSubclassOf<verse::entity>(EntityClass), FName(OwnChildName));
	verse::entity* PlainExt = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot).SetEntityName(PlainExtName));
	UTEST_NOT_NULL("Externalized plain entity placed", PlainExt);
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(PlainExt, true);
	UE::SceneGraphAPI::CreateEntity(PlainExt, TSubclassOf<verse::entity>(EntityClass), FName(OwnChildName));
	UE::SceneGraphAPI::CreateEntity(PlainExt, verse::entity::StaticClass(), FName(TEXT("KeptChild")));
	UTEST_TRUE("External map saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));

	UE_LOGF(LogTemp, Display, "[VerseClassDeleted] author: externalized instance: %ls", *ObserveLive(*InstanceExt));
	UE_LOGF(LogTemp, Display, "[VerseClassDeleted] author: externalized plain: %ls", *ObserveLive(*PlainExt));
	return true;
}

bool FEntityMetaDataVerseClassDeletedTestBase::CheckAgainstLoading(const FString& InMode)
{
	using namespace UE::EntityMetaData::Tests::VerseClassDeleted;
	using namespace UE::EntityMetaData;

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);

	const bool bDeleted = InMode != TEXT("present");
	const bool bPlaceholders = InMode.EndsWith(TEXT("-ido"));
	// What the entities hold of the probe's classes once loaded: everything with the classes present, or deleted with placeholders on
	const bool bKept = !bDeleted || bPlaceholders;
	UE_LOGF(LogTemp, Display, "[VerseClassDeleted] check (%ls): component class %ls, entity class %ls", *InMode, *GetPathNameSafe(FindLiveClass(ComponentClassName)), *GetPathNameSafe(FindLiveClass(EntityClassName)));
	UTEST_EQUAL("The probe's classes exist exactly when their Verse file does", FindLiveClass(ComponentClassName) != nullptr, !bDeleted);
	UTEST_EQUAL("Instance data object placeholders replace missing type imports exactly in the mode naming -ido", UE::FPropertyBagRepository::IsPropertyBagPlaceholderObjectFeatureEnabled(UE::FPropertyBagRepository::EPlaceholderObjectFeature::ReplaceMissingTypeImportsOnLoad), bPlaceholders);
	if (!bDeleted)
	{
		RegisterProbeComponentRules(ProbeRules);
	}

	// Metadata first, read without loading the maps
	TMap<FName, FMetaDataObservation> FromMetaData;
	ObserveMapsMetaData(*this, TEXT("VerseClassDeleted"), { ProbeMapPackage(), ProbeMapExtPackage() }, FromMetaData);

	// With the classes deleted, loading the map of the externalized entities crashes the editor (see the test's comment): not loaded then
	const bool bLoadExternal = !bDeleted;
	TMap<FName, FString> FromLoading;
	TSet<FName> LoadedWithPlaceholderComponent;
	const TPair<FString, TArray<const TCHAR*>> MapsToLoad[] = { { ProbeMapPackage(), { InstanceName, PlainName } }, { ProbeMapExtPackage(), { InstanceExtName, PlainExtName } } };
	for (const TPair<FString, TArray<const TCHAR*>>& Map : MapsToLoad)
	{
		if (Map.Key == ProbeMapExtPackage() && !bLoadExternal)
		{
			AddInfo(FString::Printf(TEXT("'%s' is not loaded: with the classes deleted, loading it crashes the editor; its metadata is checked alone."), *Map.Key));
			continue;
		}
		UPackage* MapPackage = LoadPackage(nullptr, *Map.Key, LOAD_None);
		UWorld* World = MapPackage != nullptr ? UWorld::FindWorldInPackage(MapPackage) : nullptr;
		if (!TestNotNull(*FString::Printf(TEXT("'%s' loads"), *Map.Key), World))
		{
			continue;
		}
		for (const TCHAR* Name : Map.Value)
		{
			if (const verse::entity* Loaded = FindLevelChild(*World, Name))
			{
				FromLoading.Add(FName(Name), ObserveLive(*Loaded));
				for (TNonNullPtr<verse::component> Component : Loaded->GetComponents())
				{
					if (Component->GetClass()->GetName().EndsWith(ComponentClassName) && UE::FPropertyBagRepository::IsPropertyBagPlaceholderType(Component->GetClass()))
					{
						LoadedWithPlaceholderComponent.Add(FName(Name));
					}
				}
				UE_LOGF(LogTemp, Display, "[VerseClassDeleted] loading %ls: %ls (component of a placeholder class: %ls)", Name, *FromLoading[FName(Name)], LoadedWithPlaceholderComponent.Contains(FName(Name)) ? TEXT("yes") : TEXT("no"));
			}
			else
			{
				UE_LOGF(LogTemp, Display, "[VerseClassDeleted] loading %ls: not found", Name);
			}
		}
	}

	// Pinned: what loading does (measured 2026-10-06; with placeholders, 2026-11-08). The entities load; with the classes deleted, no entity
	// has a component or a child of the deleted classes, inherited or own, unless instance data object placeholders are on, which keep them
	// with placeholder classes of the same names; with the classes present, the entities have those components and children.
	for (const TCHAR* Name : { InstanceName, PlainName, InstanceExtName, PlainExtName })
	{
		if (!bLoadExternal && (FCString::Strcmp(Name, InstanceExtName) == 0 || FCString::Strcmp(Name, PlainExtName) == 0))
		{
			continue;
		}
		const FString* Loaded = FromLoading.Find(FName(Name));
		if (!TestNotNull(FString::Printf(TEXT("Loading: '%s' loads"), Name), Loaded))
		{
			continue;
		}
		if (FCString::Strcmp(Name, PlainExtName) != 0)
		{
			TestEqual(FString::Printf(TEXT("Loading: '%s' has a component of the probe's class exactly when it exists or placeholders keep it"), Name), Loaded->Contains(ComponentClassName), bKept);
			// The scenario of mode deleted-ido: the component is kept with a placeholder class
			TestEqual(FString::Printf(TEXT("Loading: '%s''s component of the probe's class has a placeholder class exactly in mode deleted-ido"), Name), LoadedWithPlaceholderComponent.Contains(FName(Name)), bDeleted && bPlaceholders);
		}
		TestEqual(FString::Printf(TEXT("Loading: '%s' has its child of the probe's entity class exactly when the class exists or placeholders keep it"), Name), Loaded->Contains(TEXT("DeletedClass")), bKept);
	}

	// The metadata agrees, and leaves the entities usable; an entity not loaded is checked against the pinned rule alone
	for (const TCHAR* Name : { InstanceName, PlainName, InstanceExtName, PlainExtName })
	{
		const FString* Loaded = FromLoading.Find(FName(Name));
		const FMetaDataObservation* Read = FromMetaData.Find(FName(Name));
		if (!TestNotNull(FString::Printf(TEXT("Metadata: '%s' is listed"), Name), Read))
		{
			continue;
		}
		if (Loaded != nullptr)
		{
			TestEqual(FString::Printf(TEXT("Metadata: '%s' agrees with loading"), Name), Read->Description, *Loaded);
		}
		else if (!bLoadExternal)
		{
			TestEqual(FString::Printf(TEXT("Metadata: '%s' has a component or a child of the deleted classes exactly when placeholders keep them"), Name), Read->Description.Contains(ComponentClassName) || Read->Description.Contains(TEXT("DeletedClass")), bPlaceholders);
		}
		TestTrue(FString::Printf(TEXT("Metadata: '%s' is usable, as it loads (issues %s)"), Name, *LexToString(Read->Issues)), Read->Issues == EIssue::None);
		if (bDeleted && bPlaceholders && FCString::Strcmp(Name, PlainExtName) != 0)
		{
			CheckPlaceholderComponent(*this, Name, *Read);
		}
	}

	// With placeholders, the loaded map left placeholder classes in memory at the paths of the deleted classes: the metadata, read again,
	// still keeps the components unresolved, as a placeholder class in memory is not the class
	if (bDeleted && bPlaceholders)
	{
		TMap<FName, FMetaDataObservation> AfterLoading;
		ObserveMapsMetaData(*this, TEXT("VerseClassDeleted after loading"), { ProbeMapPackage() }, AfterLoading);
		for (const TCHAR* Name : { InstanceName, PlainName })
		{
			const FString* Loaded = FromLoading.Find(FName(Name));
			const FMetaDataObservation* Read = AfterLoading.Find(FName(Name));
			if (Loaded != nullptr && TestNotNull(FString::Printf(TEXT("Metadata after loading: '%s' is listed"), Name), Read))
			{
				TestEqual(FString::Printf(TEXT("Metadata after loading: '%s' agrees with loading"), Name), Read->Description, *Loaded);
				TestTrue(FString::Printf(TEXT("Metadata after loading: '%s' is usable (issues %s)"), Name, *LexToString(Read->Issues)), Read->Issues == EIssue::None);
				CheckPlaceholderComponent(*this, Name, *Read);
			}
		}
	}
	return true;
}

bool FEntityMetaDataVerseClassDeletedTestBase::CheckMetaDataPinned(const FString& InMode)
{
	using namespace UE::EntityMetaData::Tests::VerseClassDeleted;
	using namespace UE::EntityMetaData;

	const bool bPlaceholders = InMode.EndsWith(TEXT("-ido"));
	TestNull(TEXT("The deleted component class is not live"), FindLiveClass(ComponentClassName));
	TestNull(TEXT("The deleted entity class is not live"), FindLiveClass(EntityClassName));
	UTEST_EQUAL("Instance data object placeholders replace missing type imports exactly in the mode naming -ido", UE::FPropertyBagRepository::IsPropertyBagPlaceholderObjectFeatureEnabled(UE::FPropertyBagRepository::EPlaceholderObjectFeature::ReplaceMissingTypeImportsOnLoad), bPlaceholders);
	TMap<FName, FMetaDataObservation> FromMetaData;
	ObserveMapsMetaData(*this, TEXT("PinnedVerseClassDeleted"), { ProbeMapPackage(), ProbeMapExtPackage() }, FromMetaData);

	// Loading's answers, as Parity.VerseClassDeleted measured them with the classes deleted: every entity loads, without a component or a
	// child of the deleted classes, inherited or own; with instance data object placeholders on, with them, of placeholder classes
	for (const TCHAR* Name : { InstanceName, PlainName, InstanceExtName, PlainExtName })
	{
		const FMetaDataObservation* Read = FromMetaData.Find(FName(Name));
		if (!TestNotNull(FString::Printf(TEXT("'%s' is listed"), Name), Read))
		{
			continue;
		}
		TestEqual(FString::Printf(TEXT("'%s' has a component or a child of the deleted classes exactly when placeholders keep them"), Name), Read->Description.Contains(ComponentClassName) || Read->Description.Contains(TEXT("DeletedClass")), bPlaceholders);
		// Every entity has a child of the deleted entity class, inherited or own: the line above alone passes on the component without it
		TestEqual(FString::Printf(TEXT("'%s' has its child of the deleted entity class exactly when placeholders keep it"), Name), Read->Description.Contains(TEXT("DeletedClass")), bPlaceholders);
		TestTrue(FString::Printf(TEXT("'%s' is usable (issues %s)"), Name, *LexToString(Read->Issues)), Read->Issues == EIssue::None);
		if (bPlaceholders && FCString::Strcmp(Name, PlainExtName) != 0)
		{
			CheckPlaceholderComponent(*this, Name, *Read);
		}
		// A child of the deleted entity class kept by placeholders is flagged as one, so that its readers do not take it for its class
		if (bPlaceholders)
		{
			TestFalse(FString::Printf(TEXT("'%s' has a stored child of the deleted entity class"), Name), Read->DeletedClassChildIssues.IsEmpty());
			for (const TPair<FName, EIssue>& Child : Read->DeletedClassChildIssues)
			{
				TestTrue(FString::Printf(TEXT("'%s''s child %s is flagged PlaceholderClass (issues %s)"), Name, *Child.Key.ToString(), *LexToString(Child.Value)), EnumHasAnyFlags(Child.Value, EIssue::PlaceholderClass));
			}
		}
	}
	return true;
}

bool FEntityMetaDataVerseClassDeletedTestBase::CheckDeleted(const FString& InMode, const UE::EntityMetaData::Tests::Utils::FSessionResetSpec& InReset)
{
	// The metadata alone first, against fixed expectations: it loads nothing, so it reports even where loading fails
	PushContext(TEXT("PinnedVerseClassDeleted"));
	const bool bPinnedPassed = CheckMetaDataPinned(InMode);
	PopContext();
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, InReset, *FString::Printf(TEXT("VerseClassDeleted after the pinned check %s"), *InMode));
	return CheckAgainstLoading(InMode) && bPinnedPassed;
}

bool FEntityMetaDataVerseClassDeletedTestBase::RunSteps()
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::VerseClassDeleted;
	using UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession;
	using UE::EntityMetaData::Tests::Utils::FScopedBoolCVar;
	using UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep;

	// Declared first, so it runs last: the probe component's rules are removed once the content folder is deleted and the closing Verse
	// build has run
	ON_SCOPE_EXIT
	{
		ProbeRules.Reset();
	};
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("VerseClassDeleted"));
	TGuardValue<FString> ProbeFolderGuard(GProbeFolder, TestContent.GetPackagePath());
	// With the classes deleted, loading VCD_Prefab's package logs that its entity_metadata_deleted_component and DeletedClassChild cannot be
	// loaded, their classes gone; the child entities of the deleted entity class are reported not usable (ClassMissing, or PlaceholderClass
	// with placeholders on) by every read of their metadata across the modes, so any number of these is accepted
	AddExpectedMessagePlain(TEXT("because its class (EntityMetaDataVerseClassDeleted-"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { ProbeFolder() },
		.ClassNameTokens = { TEXT("VCD_") },
		.RescanPaths = { ProbeFolder() },
	};
	ON_SCOPE_EXIT
	{
		// The Verse file is not kept, whatever a step found: deleted, and its classes dropped by a Verse build
		if (IFileManager::Get().FileExists(*VerseFile()))
		{
			IFileManager::Get().DeleteDirectory(*FPaths::GetPath(VerseFile()), /*RequireExists*/ false, /*Tree*/ true);
			BuildVerseAsNewSession(*this, VerseFile());
		}
	};
	// A new editor process compiles the Verse file Write left at its start: a Verse build in the session
	bool bPassed = Write() && BuildVerseAsNewSession(*this, VerseFile());
	ResetSessionForNextStep(*this, Reset, TEXT("VerseClassDeleted after Write and its Verse build"));
	bPassed = bPassed && Author();
	ResetSessionForNextStep(*this, Reset, TEXT("VerseClassDeleted after Author"));
	bPassed = bPassed && CheckAgainstLoading(TEXT("present"));
	ResetSessionForNextStep(*this, Reset, TEXT("VerseClassDeleted after Check present"));
	if (!bPassed)
	{
		return false;
	}
	// The classes deleted: the Verse file removed, and the Verse build a new process would do at its start
	IFileManager::Get().DeleteDirectory(*FPaths::GetPath(VerseFile()), /*RequireExists*/ false, /*Tree*/ true);
	bPassed = BuildVerseAsNewSession(*this, VerseFile());
	ResetSessionForNextStep(*this, Reset, TEXT("VerseClassDeleted after the Verse file was deleted and Verse built"));
	bPassed = bPassed && CheckDeleted(TEXT("deleted"), Reset);
	ResetSessionForNextStep(*this, Reset, TEXT("VerseClassDeleted after Check deleted"));
	{
		// The same content with instance data object placeholders on: loading then keeps what the deleted classes made, with placeholder
		// classes (KEB_MissingClassObjectDroppedOnLoad)
		const FScopedBoolCVar InstanceDataObjects(TEXT("IDO.Enable"), true);
		const FScopedBoolCVar Placeholders(TEXT("IDO.Placeholder.Enable"), true);
		const FScopedBoolCVar ReplaceMissingTypes(TEXT("IDO.Placeholder.Feature.ReplaceMissingTypeImportsOnLoad"), true);
		TestTrue(TEXT("deleted-ido: instance data object placeholders replace missing type imports"), UE::FPropertyBagRepository::IsPropertyBagPlaceholderObjectFeatureEnabled(UE::FPropertyBagRepository::EPlaceholderObjectFeature::ReplaceMissingTypeImportsOnLoad));
		ResetSessionForNextStep(*this, Reset, TEXT("VerseClassDeleted before Check deleted-ido"));
		bPassed = CheckDeleted(TEXT("deleted-ido"), Reset) && bPassed;
		ResetSessionForNextStep(*this, Reset, TEXT("VerseClassDeleted after Check deleted-ido"));
	}
	ResetSessionForNextStep(*this, Reset, TEXT("VerseClassDeleted after the placeholders were turned off"));
	return bPassed;
}

namespace UE::EntityMetaData::Tests::VerseReinstancing
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;

static const TCHAR* const ComponentName = TEXT("entity_metadata_reinstance_component");

/** Source of the test component, version 1 or 2 (version 2 inserts a field and changes a default). */
static FString ReinstanceVerseSource(int32 InVersion)
{
	FString Source = FString::Printf(TEXT("using { /Verse.org/SceneGraph }\nusing { /Verse.org/Simulation }\n\n# Test component of ManualOnly.EntityMetaData.Parity.VerseReinstancing (written and deleted by the test)\n%s<public> := class<final_super>(component):\n"), ComponentName);
	if (InVersion >= 2)
	{
		Source += TEXT("    @editable\n    var Extra<public> : float = 5.0\n");
	}
	Source += TEXT("    @editable\n    var Speed<public> : float = 1.0\n");
	Source += FString::Printf(TEXT("    @editable\n    var Count<public> : int = %d\n"), InVersion >= 2 ? 3 : 2);
	return Source;
}

/**
 * Full Verse build, waited for (the editor's BuildScripts would prompt every 10 seconds, which an unattended run answers No). The compiler
 * takes its Verse file list from the asset registry, so the changed file is rescanned first.
 */
static bool RebuildVerse(const FString& InChangedFile)
{
	IAssetRegistry::GetChecked().ScanFilesSynchronous({ InChangedFile }, /*bForceRescan*/ true);
	ISolarisLoadCompilerModule::FBuildParams Params;
	Params.BuildMode = ISolarisLoadCompilerModule::EBuildMode::All;
	// Null when builds are held back (build barriers): nothing was rebuilt
	const TSharedPtr<FSolBuildResults> Results = ISolarisLoadCompilerModule::Get().RequestRebuild(Params);
	return Results.IsValid() && Results->bSuccess && !Results->HasBuildFailures();
}

/** The live (not reinstanced away) class of that name; Verse prefixes the content subfolder ("<Folder>-<name>"). */
static UClass* FindLiveClass(const FString& InName)
{
	return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(InName, /*bInExactNameToo*/ true);
}

/**
 * Record rules for the test component, registered for as long as the returned scope lives: the component's editable Verse fields, whatever
 * version of the class is live.
 */
static UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules RegisterTestComponentRules()
{
	return UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules([]() -> const UClass* { return FindLiveClass(ComponentName); }, [](const UObject&)
	{
		UE::EntityMetaData::Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject& Object, const FProperty& Property)
		{
			return Property.GetOwnerClass() == Object.GetClass() && Property.HasAnyPropertyFlags(CPF_Edit);
		};
		return RecordRules;
	});
}

static verse::entity* FindInLevel(UWorld* InWorld, FName InName)
{
	verse::entity* Root = ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel)->GetLevelEntity();
	for (TNonNullPtr<verse::entity> Child : Root->GetEntities())
	{
		if (Child->GetFName() == InName)
		{
			return Child.Get();
		}
	}
	return nullptr;
}

static verse::component* FindComponentByName(const verse::entity& InEntity, FName InName)
{
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		if (Component->GetFName() == InName)
		{
			return Component.Get();
		}
	}
	return nullptr;
}

/** A numeric field of a resolved component's payload, by Verse name; unset when the payload has no such field. */
static TOptional<double> GetPayloadNumber(const FEntityMetaDataComposedComponent& InComponent, FName InVerseName)
{
	const FProperty* Field = nullptr;
	const void* Value = InComponent.FindPayloadValue(InVerseName, &Field);
	const FNumericProperty* Numeric = CastField<FNumericProperty>(Field);
	if (Value == nullptr || Numeric == nullptr)
	{
		return {};
	}
	return Numeric->IsInteger() ? double(Numeric->GetSignedIntPropertyValue(Value)) : Numeric->GetFloatingPointPropertyValue(Value);
}

/** A member of a struct field of a material slot's value in a mesh component's payload: the slot's color parameter's channel. */
static TOptional<double> GetPayloadSlotColorChannel(const FEntityMetaDataComposedComponent& InMesh, FName InSlotName, FName InParameterName, FName InChannelName)
{
	const FProperty* SlotField = nullptr;
	const void* SlotValue = InMesh.FindPayloadValue(InSlotName, &SlotField);
	const FStructProperty* SlotStruct = CastField<FStructProperty>(SlotField);
	const FStructProperty* Parameter = SlotStruct != nullptr ? CastField<FStructProperty>(FindByVerseName(SlotStruct->Struct, InParameterName)) : nullptr;
	const FDoubleProperty* Channel = Parameter != nullptr ? CastField<FDoubleProperty>(FindByVerseName(Parameter->Struct, InChannelName)) : nullptr;
	if (SlotValue == nullptr || Parameter == nullptr || Channel == nullptr)
	{
		return {};
	}
	return Channel->GetPropertyValue_InContainer(Parameter->ContainerPtrToValuePtr<void>(SlotValue));
}

} // namespace UE::EntityMetaData::Tests::VerseReinstancing

/**
 * Generated record types follow a Verse rebuild.
 *
 * Setup: a test Verse component entity_metadata_reinstance_component (fields Speed and Count) is written into the VerseContent plugin and built. A
 * prefab P, derived from the truck prefab the test generates (MakeTruckPrefab), adds the component and sets Speed. A map places
 * EMR_Instance, an instance of P that sets Count and the R channel of the Tan material slot's color. P and the map are saved, and the
 * map's metadata is read, which fills the generated struct cache.
 *
 * Then the component's source changes shape (a field Extra inserted, Count's default changed from 2 to 3) and Verse is rebuilt with the
 * map open. The rebuild reinstances the classes (new UClass*, same path), so the generated structs must be dropped (GetRecordReadRevision
 * changes).
 *
 * Expected: the map is loaded again, and the map's records and P's, written with the old classes and read with the new ones, equal the
 * loaded entities: P's Speed, the instance's Count and Tan R, the inserted field's new default, and P's Count following the new default.
 *
 * The test deletes the Verse file and rebuilds Verse at the end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataVerseReinstancingTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.VerseReinstancing", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataVerseReinstancingTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::VerseReinstancing;
	using namespace UE::EntityMetaData;

	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	// Declared first: removed when the test returns, after the closing Verse build and the deletion of the content folder
	const UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules ComponentRules = RegisterTestComponentRules();

	const FString VerseFile = FPaths::Combine(FPaths::ProjectPluginsDir(), TEXT("VerseContent/Content/EntityMetaDataReinstance"), FString(ComponentName) + TEXT(".verse"));
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		if (!IFileManager::Get().DeleteDirectory(*FPaths::GetPath(VerseFile), /*RequireExists*/ false, /*Tree*/ true))
		{
			AddError(FString::Printf(TEXT("The test's Verse folder '%s' could not be deleted"), *FPaths::GetPath(VerseFile)));
		}
		if (!RebuildVerse(VerseFile))
		{
			AddError(TEXT("The closing Verse build failed: the test's Verse classes may still be live"));
		}
	};
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("Reinstance"));
	const FString Folder = TestContent.GetPackagePath();
	const UEntityPrefab* BasePrefab = UE::EntityMetaData::Tests::Content::MakeTruckPrefab(*this, Folder);
	UTEST_NOT_NULL("Base prefab (the truck prefab)", BasePrefab);
	// Part of prefab names, which must be Verse identifiers: the short form's "-" is not allowed
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8).Replace(TEXT("-"), TEXT("_"));

	// Version 1. A file an earlier run left (an editor that crashed or was ended) is deleted before the write
	IFileManager::Get().DeleteDirectory(*FPaths::GetPath(VerseFile), /*RequireExists*/ false, /*Tree*/ true);
	if (!TestTrue(TEXT("Verse source v1 written"), FFileHelper::SaveStringToFile(ReinstanceVerseSource(1), *VerseFile)) || !TestTrue(TEXT("Verse v1 builds"), RebuildVerse(VerseFile)))
	{
		return false;
	}
	UClass* OldClass = FindLiveClass(ComponentName);
	if (!TestNotNull(TEXT("Test component class (v1)"), OldClass))
	{
		return false;
	}
	TestEqual(TEXT("The test component's fields are recorded"), UE::EntityMetaData::Generated::GetRecordedProperties(*OldClass).Num(), 2);

	// P adds the component and sets Speed; the instance sets Count and the Tan color R
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(BasePrefab->GeneratedClass), *FString::Printf(TEXT("EMR_Prefab_%s"), *RunId), Folder / FString::Printf(TEXT("EMR_Prefab_%s"), *RunId));
	if (!TestNotNull(TEXT("P is created"), Prefab) || !TestTrue(TEXT("P is created, with its generated class"), Prefab->GeneratedClass != nullptr))
	{
		return false;
	}
	auto PrefabRoot = [Prefab]() { return Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject()); };
	verse::component* Added = UE::SceneGraphAPI::CreateComponent(PrefabRoot(), TSubclassOf<verse::component>(OldClass));
	if (!TestNotNull(TEXT("P adds the test component"), Added))
	{
		return false;
	}
	const FName AddedName = Added->GetFName();
	SetDouble("Speed", 3.0, *Added);
	FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	TestTrue(TEXT("P saved"), UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));

	// The empty map is saved before the instance is placed, as in VerseClassDeleted, so the instance is placed in a map that already has its
	// package name and folder
	const FString MapPath = Folder / FString::Printf(TEXT("EMR_Map_%s"), *RunId);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(false);
	UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* PlacedInstance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName("EMR_Instance"));
	UTEST_NOT_NULL("The instance is placed", PlacedInstance);
	const FName InstanceName = PlacedInstance->GetFName();
	{
		verse::entity* Instance = FindInLevel(World, InstanceName);
		UTEST_NOT_NULL("The instance is in the level", Instance);
		verse::component* InstanceAdded = FindComponentByName(*Instance, AddedName);
		UTEST_NOT_NULL("The instance has P's test component", InstanceAdded);
		verse::mesh_component* InstanceMesh = FindComponent<verse::mesh_component>(*Instance);
		UTEST_NOT_NULL("The instance has a mesh component", InstanceMesh);
		UObject* TanSlot = SlotWrapper(*InstanceMesh, "Tan");
		UTEST_NOT_NULL("The instance's mesh has the Tan slot", TanSlot);
		SetInt64("Count", 7, *InstanceAdded);
		SetStructMember("MyColorParam", "R", 0.8, *TanSlot);
	}
	TestTrue(TEXT("Map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();

	// The metadata of version 1, which fills the generated struct cache; read from the map as loaded from disk, which stays open
	UEditorLoadingAndSavingUtils::NewBlankMap(false);
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	UTEST_NOT_NULL("v1: the map loaded", World);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);
	{
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("The world has entity metadata", WorldMetaData);
		WorldMetaData->Refresh();
		const FEntityMetaDataId Id = WorldMetaData->GetStore().FindEntity(FSoftObjectPath(FindInLevel(World, InstanceName)));
		const Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const FEntityMetaDataComposedRecord* Record = Tree != nullptr ? Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(Id)) : nullptr;
		const FEntityMetaDataComposedComponent* Component = Record != nullptr ? Record->Components.Find(AddedName) : nullptr;
		TArray<TPair<FName, FTopLevelAssetPath>> Components;
		if (Record != nullptr)
		{
			Read::GetComponentClasses(*Record, Components);
		}
		AddInfo(FString::Printf(TEXT("v1: instance in the metadata: %d, issues %s, components: %s"), Id.IsSet(), Id.IsSet() ? *LexToString(WorldMetaData->GetStore().GetEntityIssues(Id)) : TEXT("-"), *FString::JoinBy(Components, TEXT(", "), [](const TPair<FName, FTopLevelAssetPath>& Pair) { return Pair.Key.ToString() + TEXT("=") + Pair.Value.GetAssetName().ToString(); })));
		if (TestNotNull(TEXT("v1: the instance's metadata has the test component"), Component))
		{
			TestEqual(TEXT("v1: the instance's metadata has P's Speed"), GetPayloadNumber(*Component, "Speed").Get(-1.0), 3.0);
			TestEqual(TEXT("v1: the instance's metadata has its own Count"), GetPayloadNumber(*Component, "Count").Get(-1.0), 7.0);
		}
	}
	const int32 NumTypesBefore = UE::EntityMetaData::Generated::GetNumCachedGeneratedStructs();
	TestTrue(TEXT("v1: reading the metadata generated structs"), NumTypesBefore > 0);

	// Version 2, rebuilt with the map open
	// Dropping the generated structs changes the record read revision (GetRecordReadRevision)
	const uint32 RevisionBefore = UE::EntityMetaData::Generated::GetRecordReadRevision();
	if (!TestTrue(TEXT("Verse source v2 written"), FFileHelper::SaveStringToFile(ReinstanceVerseSource(2), *VerseFile)) || !TestTrue(TEXT("Verse v2 builds"), RebuildVerse(VerseFile)))
	{
		return false;
	}
	UClass* NewClass = FindLiveClass(ComponentName);
	if (!TestNotNull(TEXT("Test component class (v2)"), NewClass))
	{
		return false;
	}
	TestTrue(TEXT("The test component class was reinstanced"), NewClass != OldClass);
	TestNotNull(TEXT("The new class has the inserted field"), FindByVerseName(NewClass, "Extra"));
	TestTrue(TEXT("The rebuild dropped the generated structs"), UE::EntityMetaData::Generated::GetRecordReadRevision() != RevisionBefore);

	// The world that stayed open during the rebuild: composed again in place, with the new class and current generated structs
	{
		UEntityWorldMetaData* OpenMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("In place: the open world has entity metadata", OpenMetaData);
		const FEntityMetaDataStore& OpenStore = OpenMetaData->GetStore();
		const FEntityMetaDataId OpenId = OpenStore.FindEntity(FSoftObjectPath(FindInLevel(World, InstanceName)));
		const Read::FResolvedEntityTree* OpenTree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const FEntityMetaDataComposedRecord* OpenRecord = OpenTree != nullptr ? Read::FindComposedRecord(*OpenTree, OpenTree->FindByStoreEntity(OpenId)) : nullptr;
		const FEntityMetaDataComposedComponent* OpenComponent = OpenRecord != nullptr ? OpenRecord->Components.Find(AddedName) : nullptr;
		if (TestNotNull(TEXT("In place: the instance's metadata has the test component"), OpenComponent))
		{
			TestTrue(TEXT("In place: the metadata's test component is of the new class"), OpenComponent->Class == NewClass);
			TestFalse(FString::Printf(TEXT("In place: the test component's values are of a current generated struct ('%s')"), *GetNameSafe(OpenComponent->Payload.GetScriptStruct())), GetNameSafe(OpenComponent->Payload.GetScriptStruct()).Contains(TEXT("_Old")));
		}
	}

	UEditorLoadingAndSavingUtils::NewBlankMap(false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	const verse::entity* Loaded = World != nullptr ? FindInLevel(World, InstanceName) : nullptr;
	if (!TestNotNull(TEXT("Instance reloaded"), Loaded))
	{
		return false;
	}
	const verse::component* LoadedComponent = FindComponentByName(*Loaded, AddedName);
	const verse::mesh_component* LoadedMesh = FindComponent<verse::mesh_component>(*Loaded);
	if (!TestNotNull(TEXT("Loading: the instance has the test component"), LoadedComponent) || !TestNotNull(TEXT("Loading: the instance has its mesh"), LoadedMesh))
	{
		return false;
	}

	// Pinned: what package loading produces today
	TestTrue(TEXT("Loading: the instance's test component is of the new class"), LoadedComponent->GetClass() == NewClass);
	TestEqual(TEXT("Loading: P's Speed reaches the instance"), GetDoubleValue(*LoadedComponent, "Speed"), 3.0);
	TestEqual(TEXT("Loading: the instance keeps its Count"), GetInt64Value(*LoadedComponent, "Count"), int64(7));
	TestEqual(TEXT("Loading: the inserted field has its new default"), GetDoubleValue(*LoadedComponent, "Extra"), 5.0);
	TestEqual(TEXT("Loading: the instance keeps its Tan color R"), GetStructMemberValue(*SlotWrapper(*LoadedMesh, "Tan"), "MyColorParam", "R"), 0.8);
	const verse::component* PComponent = FindComponentByName(*PrefabRoot(), AddedName);
	if (TestNotNull(TEXT("Loading: P has the test component"), PComponent))
	{
		TestEqual(TEXT("Loading: P's Count follows the new default"), GetInt64Value(*PComponent, "Count"), int64(3));
	}

	// The records written with the old classes, read with the new ones: metadata = loading
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The reloaded world has entity metadata", WorldMetaData);
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	const FEntityMetaDataId Id = Store.FindEntity(FSoftObjectPath(Loaded));
	UTEST_TRUE("The instance is in the reloaded metadata", Id.IsSet());
	TestEqual(FString::Printf(TEXT("The instance is usable (%s)"), *LexToString(Store.GetEntityIssues(Id))), Store.IsEntityUsable(Id), true);
	const Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	const FEntityMetaDataComposedRecord* Record = Tree != nullptr ? Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(Id)) : nullptr;
	UTEST_NOT_NULL("The instance resolves a generated record", Record);
	const FEntityMetaDataComposedComponent* Component = Record->Components.Find(AddedName);
	const FEntityMetaDataComposedComponent* Mesh = Record->FindComponentOfKeyType<verse::mesh_component>();
	if (TestNotNull(TEXT("The instance's metadata has the test component"), Component))
	{
		TestTrue(TEXT("The metadata's test component is of the new class"), Component->Class == NewClass);
		TestFalse(FString::Printf(TEXT("The test component's values are of a current generated struct ('%s')"), *GetNameSafe(Component->Payload.GetScriptStruct())), GetNameSafe(Component->Payload.GetScriptStruct()).Contains(TEXT("_Old")));
		TestEqual(TEXT("The metadata has P's Speed, as loading"), GetPayloadNumber(*Component, "Speed").Get(-1.0), GetDoubleValue(*LoadedComponent, "Speed"));
		TestEqual(TEXT("The metadata keeps the instance's Count, as loading"), GetPayloadNumber(*Component, "Count").Get(-1.0), double(GetInt64Value(*LoadedComponent, "Count")));
		TestEqual(TEXT("The metadata has the inserted field's new default, as loading"), GetPayloadNumber(*Component, "Extra").Get(-1.0), GetDoubleValue(*LoadedComponent, "Extra"));
	}
	if (TestNotNull(TEXT("The instance's metadata has its mesh component"), Mesh))
	{
		TestEqual(TEXT("The metadata keeps the instance's Tan color R, as loading"), GetPayloadSlotColorChannel(*Mesh, "Tan", "MyColorParam", "R").Get(-1.0), GetStructMemberValue(*SlotWrapper(*LoadedMesh, "Tan"), "MyColorParam", "R"));
	}

	// P's own level, from P's class metadata, read again after the rebuild dropped that class metadata
	const FEntityClassMetaData* PClass = ClassMetaData->FindOrLoad(FTopLevelAssetPath(Prefab->GeneratedClass));
	UTEST_NOT_NULL("P has class metadata after the rebuild", PClass);
	const FEntityMetaDataId PRoot = UE::EntityMetaData::Tests::Utils::FindFirstRoot(PClass->Templates);
	const FEntityMetaDataComposedRecord* PRecord = PClass->Templates.IsValid(PRoot) ? PClass->Templates.FindComposedRecord(PRoot) : nullptr;
	const FEntityMetaDataComposedComponent* PMetaDataComponent = PRecord != nullptr ? PRecord->Components.Find(AddedName) : nullptr;
	if (TestNotNull(TEXT("P's metadata has the test component"), PMetaDataComponent) && PComponent != nullptr)
	{
		TestEqual(TEXT("P's metadata Count follows the new default, as loading"), GetPayloadNumber(*PMetaDataComponent, "Count").Get(-1.0), double(GetInt64Value(*PComponent, "Count")));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
