// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "EntityMetaDataPackageScan.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "MetaData/MeshComponentMetaData.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/UObjectIterator.h"
#include "EntityMetaDataStore.h"
#include "EntityMetaDataTestHooksPrivate.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "Tests/Read/EntityMetaDataComposedStoreDescription.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Compose/EntityMetaDataInheritanceChain.h"
#include "Tests/Parity/EntityMetaDataParentChainTest.h"
#include "EntityPrefab.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Misc/App.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "HAL/PlatformFileManager.h"
#include "LevelEntity.h"
#include "MeshEntityComponent.h"
#include "Misc/PackageName.h"
#include "Misc/PackagePath.h"
#include "Misc/Paths.h"
#include "SceneGraphUtil.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "TransformEntityComponent.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "Misc/ScopeExit.h"
#include "ObjectTools.h"
#include "UObject/StrongObjectPtr.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"

/*
 * Commit on success: the world metadata applying each package a save wrote at the end of the save, read from the file the save wrote, and a
 * save that fails changing nothing.
 */
namespace UE::EntityMetaData::Tests::CommitOnSave
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using namespace UE::EntityMetaData;
using UE::EntityMetaData::Tests::Utils::ScanAndComposeMap;


/** A metadata struct's value as bytes, every property included (a non-persistent archive writes transient ones too), references as paths. */
static TArray<uint8> ValueBytes(const UScriptStruct& InStruct, const void* InMemory)
{
	TArray<uint8> Bytes;
	FMemoryWriter Writer(Bytes);
	FObjectAndNameAsStringProxyArchive Archive(Writer, /*bInLoadIfFindFails*/ false);
	const_cast<UScriptStruct&>(InStruct).SerializeItem(Archive, const_cast<void*>(InMemory), /*Defaults*/ nullptr);
	return Bytes;
}

/** Two values of one struct type: the same bytes and identical property by property. */
static bool SameValue(const UScriptStruct& InStruct, const void* InA, const void* InB)
{
	return ValueBytes(InStruct, InA) == ValueBytes(InStruct, InB) && InStruct.CompareScriptStruct(InA, InB, PPF_None);
}

/** Every entity of InA in InB, with the same class and the same metadata structs, folded values included; and as many entities. */
static void CompareStores(FAutomationTestBase& InTest, const TCHAR* InWhat, const FEntityMetaDataStore& InA, const FEntityMetaDataStore& InB)
{
	InTest.TestEqual(*FString::Printf(TEXT("%s: entities"), InWhat), InA.Num(), InB.Num());
	int32 NumMissing = 0;
	int32 NumDifferent = 0;
	InA.ForEachEntity([&](FEntityMetaDataId Id)
	{
		const FSoftObjectPath& Path = InA.GetRecord(Id).Path;
		const FEntityMetaDataId Other = InB.FindEntity(Path);
		if (!InB.IsValid(Other))
		{
			++NumMissing;
			InTest.AddError(FString::Printf(TEXT("%s: '%s' is missing"), InWhat, *Path.ToString()));
			return;
		}
		bool bSame = InA.GetClassPath(Id) == InB.GetClassPath(Other) && InA.GetMetadataRefs(Id).Num() == InB.GetMetadataRefs(Other).Num();
		for (const FMetadataRef& Ref : InA.GetMetadataRefs(Id))
		{
			const UScriptStruct* Struct = InA.GetMetadataStruct(Ref);
			const FMetadataRef* OtherRef = InB.GetMetadataRefs(Other).FindByPredicate([&InB, Struct](const FMetadataRef& Candidate) { return InB.GetMetadataStruct(Candidate) == Struct; });
			bSame = bSame && Struct != nullptr && OtherRef != nullptr && SameValue(*Struct, InA.GetMetadata(Ref), InB.GetMetadata(*OtherRef));
		}
		if (!bSame)
		{
			++NumDifferent;
			InTest.AddError(FString::Printf(TEXT("%s: '%s' differs"), InWhat, *Path.ToString()));
		}
	});
	InTest.AddInfo(FString::Printf(TEXT("%s: %d entities compared, %d missing, %d different."), InWhat, InA.Num(), NumMissing, NumDifferent));
}

/** Counts the saves whose end the engine reports (PackageSavedWithContextEvent) while it lives. */
struct FSaveCapture
{
	FSaveCapture()
	{
		SavedHandle = UPackage::PackageSavedWithContextEvent.AddLambda([this](const FString& Filename, UPackage* Package, FObjectPostSaveContext Context)
		{
			++NumSaved;
		});
	}

	~FSaveCapture()
	{
		UPackage::PackageSavedWithContextEvent.Remove(SavedHandle);
	}

	int32 NumSaved = 0;
	FDelegateHandle SavedHandle;
};

static verse::entity* RootOfLevel(UWorld* InWorld)
{
	return ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel)->GetLevelEntity();
}

/** The world metadata's store composed as a fresh scan of the saved map composes it: every difference of their descriptions is an error. */
static void CheckStoreEqualsFreshScan(FAutomationTestBase& InTest, const TCHAR* InLabel, const UEntityWorldMetaData& InWorldMetaData, const FString& InMapPath, UEntityClassMetaData* InClassMetaData)
{
	FEntityMetaDataStore Fresh;
	ScanAndComposeMap(InMapPath, InClassMetaData, Fresh);
	TMap<FString, FString> Kept;
	TMap<FString, FString> Scanned;
	Tests::DescribeComposedStore(InWorldMetaData.GetStore(), InClassMetaData, Kept);
	Tests::DescribeComposedStore(Fresh, InClassMetaData, Scanned);
	// The order of an entity's children follows when the store met them: an entity applied after its siblings comes last, where a scan
	// meets it in folder order. Compared as sets
	for (TMap<FString, FString>* Lines : { &Kept, &Scanned })
	{
		for (TPair<FString, FString>& Line : *Lines)
		{
			TArray<FString> Segments;
			Line.Value.ParseIntoArray(Segments, TEXT(" | "));
			for (FString& Segment : Segments)
			{
				int32 Close = INDEX_NONE;
				if (Segment.StartsWith(TEXT("children ")) && Segment.FindChar(TEXT(')'), Close))
				{
					TArray<FString> Names;
					Segment.RightChop(Close + 1).ParseIntoArrayWS(Names);
					Names.Sort();
					Segment = Segment.Left(Close + 1) + TEXT(" ") + FString::Join(Names, TEXT(" "));
				}
			}
			Line.Value = FString::Join(Segments, TEXT(" | "));
		}
	}
	TArray<FString> Diffs;
	Tests::DiffComposedStoreDescriptions(Kept, Scanned, Diffs);
	for (int32 Index = 0; Index < FMath::Min(Diffs.Num(), 20); ++Index)
	{
		InTest.AddError(FString::Printf(TEXT("%s: the world store differs from a fresh scan: %s"), InLabel, *Diffs[Index]));
	}
	InTest.TestTrue(*FString::Printf(TEXT("%s: the world store equals a fresh scan (%d lines, %d differences)"), InLabel, Kept.Num(), Diffs.Num()), Diffs.IsEmpty() && !Kept.IsEmpty());
}

/** Every entity of a store by id, with its path, as they are now. */
static TMap<FEntityMetaDataId, FString> PathsById(const FEntityMetaDataStore& InStore)
{
	TMap<FEntityMetaDataId, FString> Paths;
	InStore.ForEachEntity([&InStore, &Paths](FEntityMetaDataId Id)
	{
		Paths.Add(Id, InStore.GetEntityPath(Id).ToString());
	});
	return Paths;
}

/**
 * The lines LogEntityMetaData writes while it lives, from any thread. LogEntityMetaData is raised to Verbose for its lifetime, so that
 * the Verbose lines are written too, and put back to its boot-time verbosity at the end.
 */
class FCapturedMetaDataLog : public FOutputDevice
{
public:
	struct FLine
	{
		ELogVerbosity::Type Verbosity = ELogVerbosity::NoLogging;
		FString Message;
	};

	FCapturedMetaDataLog()
	{
		GEngine->Exec(nullptr, TEXT("Log LogEntityMetaData Verbose"));
		GLog->AddOutputDevice(this);
	}

	virtual ~FCapturedMetaDataLog() override
	{
		GLog->RemoveOutputDevice(this);
		GEngine->Exec(nullptr, TEXT("Log LogEntityMetaData Default"));
	}

	virtual void Serialize(const TCHAR* InMessage, ELogVerbosity::Type InVerbosity, const FName& InCategory) override
	{
		static const FName NAME_LogEntityMetaData(TEXT("LogEntityMetaData"));
		if (InCategory == NAME_LogEntityMetaData)
		{
			FScopeLock Lock(&Mutex);
			Lines.Add({ ELogVerbosity::Type(InVerbosity & ELogVerbosity::VerbosityMask), InMessage });
		}
	}

	virtual bool CanBeUsedOnMultipleThreads() const override
	{
		return true;
	}

	/** The lines captured so far, once everything logged has reached this device; the next call returns the lines logged after. */
	TArray<FLine> TakeLines()
	{
		GLog->Flush();
		FScopeLock Lock(&Mutex);
		return MoveTemp(Lines);
	}

private:
	FCriticalSection Mutex;
	TArray<FLine> Lines;
};

/**
 * InLines were captured while some packages were read once each: every package they name as saved without entity metadata is named once,
 * at Verbose, InExpectedPackage among them, and no Warning or Error names a package saved without entity metadata or an entity
 * MetaDataUnreadable, nor says that an entity's metadata is not usable: what follows from metadata the scan could not use (the
 * BaseUnavailable and RecordMissing compose adds) is logged at Verbose, as the scan's own line is.
 */
static void CheckSavedWithoutMetaDataLogged(FAutomationTestBase& InTest, const TCHAR* InLabel, const TArray<FCapturedMetaDataLog::FLine>& InLines, const FString& InExpectedPackage)
{
	TMap<FString, int32> NumByPackage;
	for (const FCapturedMetaDataLog::FLine& Line : InLines)
	{
		const bool bWithoutMetaData = Line.Message.Contains(TEXT("was saved without entity metadata"));
		if (Line.Verbosity <= ELogVerbosity::Warning && (bWithoutMetaData || Line.Message.Contains(TEXT("MetaDataUnreadable")) || Line.Message.Contains(TEXT("is not usable"))))
		{
			InTest.AddError(FString::Printf(TEXT("%s: logged at %s: %s"), InLabel, ToString(Line.Verbosity), *Line.Message));
		}
		FString Package;
		if (bWithoutMetaData && Line.Verbosity == ELogVerbosity::Verbose && Line.Message.StartsWith(TEXT("'")) && Line.Message.Split(TEXT("' was saved"), &Package, nullptr))
		{
			++NumByPackage.FindOrAdd(Package.RightChop(1));
		}
	}
	InTest.TestTrue(*FString::Printf(TEXT("%s: '%s' is logged as saved without entity metadata, at Verbose"), InLabel, *InExpectedPackage), NumByPackage.Contains(InExpectedPackage));
	for (const TPair<FString, int32>& Pair : NumByPackage)
	{
		InTest.TestEqual(*FString::Printf(TEXT("%s: '%s' is logged as saved without entity metadata once"), InLabel, *Pair.Key), Pair.Value, 1);
	}
}

/**
 * Checks the child entity at InChildPath that its parent's level added under the instance at InParentPath (no template child of its name),
 * as InStore reads it: never TemplateChildMissing (loading creates it), listed among the parent's resolved children (by InChildBaseName),
 * and read Unavailable with BaseUnavailable when bInUnknown (its record could not be read, so whether its level added it is unknown),
 * else read Valid and usable.
 */
static void CheckAddedChild(FAutomationTestBase& InTest, const TCHAR* InLabel, const FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, const FSoftObjectPath& InParentPath, const FSoftObjectPath& InChildPath, FName InChildBaseName, bool bInUnknown)
{
	const FEntityMetaDataId Id = InStore.FindEntity(InChildPath);
	if (!InTest.TestTrue(*FString::Printf(TEXT("%s: the added child is in the store"), InLabel), Id.IsSet()))
	{
		return;
	}
	const EIssue Issues = InStore.GetEntityIssues(Id);
	InTest.TestFalse(*FString::Printf(TEXT("%s: the added child is not TemplateChildMissing (issues: %s)"), InLabel, *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::TemplateChildMissing));
	InTest.TestEqual(*FString::Printf(TEXT("%s: the added child BaseUnavailable (issues: %s)"), InLabel, *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::BaseUnavailable), bInUnknown);
	InTest.TestEqual(*FString::Printf(TEXT("%s: the added child usable"), InLabel), InStore.IsEntityUsable(Id), !bInUnknown);
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(InStore, InClassMetaData);
	const UE::EntityMetaData::Read::FResolvedEntityId Child = UE::EntityMetaData::Tests::GymLookup::FindResolvedChild(*Tree, Tree->FindByStoreEntity(InStore.FindEntity(InParentPath)), InChildBaseName);
	if (!InTest.TestTrue(*FString::Printf(TEXT("%s: the added child is listed among its parent's resolved children"), InLabel), Child.IsSet()))
	{
		return;
	}
	TArray<TPair<FName, FTopLevelAssetPath>> Components;
	const UE::EntityMetaData::Read::FReadResult Result = UE::EntityMetaData::Read::GetComponentClasses(*Tree, Child, Components);
	const UE::EntityMetaData::Read::EReadStatus Expected = bInUnknown ? UE::EntityMetaData::Read::EReadStatus::Unavailable : UE::EntityMetaData::Read::EReadStatus::Valid;
	InTest.TestEqual(*FString::Printf(TEXT("%s: the added child's component classes read %s"), InLabel, UE::EntityMetaData::Read::LexToString(Expected)), FString(UE::EntityMetaData::Read::LexToString(Result.Status)), FString(UE::EntityMetaData::Read::LexToString(Expected)));
}

/**
 * Runs InCheck, one check of a test that runs several in turn on shared content, with InName for the context of every event it adds: a
 * failure names its check, and a check that stops at a failed condition (a UTEST_ macro returns false from InCheck) ends that check only,
 * the next one runs. The core ticker is then ticked once (Utils::NotifyPendingPackageChanges), as the editor's next frame between two
 * tests would, so that what the check left for the next tick is applied before the next check starts. The check's time is logged as an
 * info.
 */
static void RunSubCheck(FAutomationTestBase& InTest, const TCHAR* InName, TFunctionRef<bool()> InCheck)
{
	const double Start = FPlatformTime::Seconds();
	InTest.PushContext(InName);
	const bool bRanToItsEnd = InCheck();
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	InTest.PopContext();
	InTest.AddInfo(FString::Printf(TEXT("[%s] %s in %.1f s"), InName, bRanToItsEnd ? TEXT("ran to its end") : TEXT("stopped at a failed condition"), FPlatformTime::Seconds() - Start));
}

} // namespace UE::EntityMetaData::Tests::CommitOnSave

/**
 * A save of a map holding CommitOnSave_Plain, a plain entity with a mesh whose sort priority is set to 3, its child CommitOnSave_Child, and
 * CommitOnSave_Instance, an instance of the truck prefab the test makes (MakeTruckPrefab) moved to (10, 20, 30): the world metadata reads
 * the saved packages from their files at the end of the save, and then holds what a fresh scan of the saved map gives.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCommitOnSaveEqualsFileTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.CommitOnSave.SavedContentsEqualTheFile", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataCommitOnSaveEqualsFileTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::CommitOnSave;

	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("CommitOnSave"));
	const FString Folder = TestContent.GetPackagePath();
	const UEntityPrefab* TruckPrefab = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, Folder);
	if (TruckPrefab == nullptr)
	{
		return true;
	}
	UClass* TruckClass = TruckPrefab->GeneratedClass.Get();
	UTEST_NOT_NULL("The truck prefab's class", TruckClass);
	const FString MapPath = Folder / FString::Printf(TEXT("CommitOnSave_Map_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = RootOfLevel(World);

	verse::entity* Plain = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(TEXT("CommitOnSave_Plain")));
	UTEST_NOT_NULL("Plain entity placed", Plain);
	verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Plain, verse::mesh_component::StaticClass()));
	UTEST_NOT_NULL("Mesh added", Mesh);
	SetInt64("TranslucencySortPriority", 3, *Mesh);
	verse::entity* Child = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(Plain, verse::entity::StaticClass()).SetEntityName(TEXT("CommitOnSave_Child")));
	UTEST_NOT_NULL("Child entity placed", Child);
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(TruckClass)).SetEntityName(TEXT("CommitOnSave_Instance")));
	UTEST_NOT_NULL("Truck instance placed", Instance);
	verse::transform_component* InstanceTransform = FindComponent<verse::transform_component>(*Instance);
	UTEST_NOT_NULL("The truck instance has a transform component", InstanceTransform);
	SetLocalTranslation(FVector(10.0, 20.0, 30.0), *InstanceTransform);

	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata", WorldMetaData);
	const FSoftObjectPath PlainPath(Plain);
	{
		FSaveCapture Capture;
		UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		AddInfo(FString::Printf(TEXT("The save wrote %d packages."), Capture.NumSaved));
	}
	WorldMetaData->FlushPendingPackageChanges();

	TestTrue(TEXT("The world metadata holds the plain entity"), WorldMetaData->GetStore().IsValid(WorldMetaData->GetStore().FindEntity(PlainPath)));

	// The world metadata against a fresh scan of the saved map
	TestTrue(TEXT("The world metadata holds the saved map's entities"), WorldMetaData->GetStore().Num() >= 5);
	FEntityMetaDataStore Fresh;
	ScanAndComposeMap(MapPath, ClassMetaData, Fresh);
	CompareStores(*this, TEXT("World metadata after the save, against a fresh scan"), WorldMetaData->GetStore(), Fresh);
	CheckStoreEqualsFreshScan(*this, TEXT("World metadata after the save, composed"), *WorldMetaData, MapPath, ClassMetaData);
	return true;
}

/**
 * Commit on save, the checks that each save a map of their own made in the session with plain entities that have a mesh, run in turn in
 * one content folder: each check is named after what it checks (the names below), every event it adds has that name for its context,
 * and a check that stops at a failed condition ends that check only. Each check makes its map in a new blank map, and removes its
 * listeners and restores the file it made read-only before the next one starts. NewMapRefreshReadsItsFile first; then
 * FailedSaveCommitsNothing; ComposeInputsChangeReportsEveryEntity last, as it drops the generated structs and every cached class (the
 * component record rules change) and leaves its world store composed under changed inputs.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCommitOnSaveSharedContentTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.CommitOnSave.SharedContent", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataCommitOnSaveSharedContentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::CommitOnSave;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("CommitOnSaveShared"));
	const FString Folder = TestContent.GetPackagePath();

	// A map created in the session and saved has a file, which a Refresh of its world metadata reads: a new blank map (no file: a Refresh reads
	// nothing), saved, given two entities with a mesh, saved again; its world package may still be flagged as newly created (the engine keeps
	// PKG_NewlyCreated on it until the map is opened again, logged), and a Refresh then holds what a fresh scan of the saved map gives, as the
	// store did from the commits before it.
	RunSubCheck(*this, TEXT("Parity.CommitOnSave.NewMapRefreshReadsItsFile"), [&]() -> bool
	{
		const FString MapPath = Folder / FString::Printf(TEXT("CommitOnSaveNewMap_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UTEST_NOT_NULL("New blank map", World);
		{
			UEntityWorldMetaData* Unsaved = UEntityWorldMetaData::Get(World);
			UTEST_NOT_NULL("World metadata of the unsaved map", Unsaved);
			Unsaved->Refresh();
			TestEqual(TEXT("A map never saved has no file: a Refresh reads nothing"), Unsaved->GetStore().Num(), 0);
		}
		UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		for (int32 Index = 0; Index < 2; ++Index)
		{
			verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), verse::entity::StaticClass()).SetEntityName(*FString::Printf(TEXT("CommitOnSaveNewMap_Entity%d"), Index)));
			UTEST_NOT_NULL("Entity placed", Entity);
			verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, verse::mesh_component::StaticClass()));
			UTEST_NOT_NULL("Mesh added", Mesh);
			SetInt64("TranslucencySortPriority", 5 + Index, *Mesh);
		}
		UTEST_TRUE("Map saved with its entities", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("World metadata", WorldMetaData);
		WorldMetaData->FlushPendingPackageChanges();
		AddInfo(FString::Printf(TEXT("After its saves the world package '%s' is %sflagged as newly created; loaded path '%s'."), *World->GetPackage()->GetName(), World->GetPackage()->HasAnyPackageFlags(PKG_NewlyCreated) ? TEXT("") : TEXT("not "), *World->GetPackage()->GetLoadedPath().GetPackageName()));
		const int32 NumCommitted = WorldMetaData->GetStore().Num();
		TestTrue(TEXT("The commits hold the level root and the two entities"), NumCommitted >= 3);

		// A Refresh broadcasts OnStoreRebuilt once, at its end, and no OnStoreChanged; an id taken before it reads as invalid after it
		FEntityMetaDataId TakenBefore;
		WorldMetaData->GetStore().ForEachEntity([&TakenBefore](FEntityMetaDataId Id) { TakenBefore = TakenBefore.IsSet() ? TakenBefore : Id; });
		int32 NumRebuilt = 0;
		int32 NumChanged = 0;
		int32 NumRecordsAtRebuilt = INDEX_NONE;
		const FDelegateHandle RebuiltHandle = WorldMetaData->OnStoreRebuilt().AddLambda([&NumRebuilt, &NumRecordsAtRebuilt](const FEntityMetaDataStore& Rebuilt)
		{
			++NumRebuilt;
			NumRecordsAtRebuilt = Rebuilt.Num();
		});
		const FDelegateHandle RefreshChangedHandle = WorldMetaData->OnStoreChanged().AddLambda([&NumChanged](const FEntityMetaDataStore&, const FEntityMetaDataChanges&) { ++NumChanged; });
		WorldMetaData->Refresh();
		WorldMetaData->OnStoreRebuilt().Remove(RebuiltHandle);
		WorldMetaData->OnStoreChanged().Remove(RefreshChangedHandle);
		TestEqual(TEXT("A Refresh broadcasts OnStoreRebuilt exactly once"), NumRebuilt, 1);
		TestEqual(TEXT("at its end: the store is rebuilt when it is broadcast"), NumRecordsAtRebuilt, WorldMetaData->GetStore().Num());
		TestEqual(TEXT("A Refresh broadcasts no OnStoreChanged"), NumChanged, 0);
		TestTrue(TEXT("An id taken before the Refresh reads as invalid after it"), TakenBefore.IsSet() && !WorldMetaData->GetStore().IsValid(TakenBefore));
		FEntityMetaDataStore Fresh;
		ScanAndComposeMap(MapPath, ClassMetaData, Fresh);
		TestTrue(TEXT("The saved map's file holds its entities"), Fresh.Num() >= 3);
		TestEqual(TEXT("A Refresh keeps what the commits held"), WorldMetaData->GetStore().Num(), NumCommitted);
		CompareStores(*this, TEXT("World metadata after a Refresh of the map created in the session, against a fresh scan"), WorldMetaData->GetStore(), Fresh);
		CheckStoreEqualsFreshScan(*this, TEXT("World metadata after a Refresh of the map created in the session, composed"), *WorldMetaData, MapPath, ClassMetaData);
		return true;
	});

	// A save that fails commits nothing: the package of an entity of a map (the map's package, or the entity's own with one file per entity),
	// whose file is read-only, edited and saved: the save fails, no save end is reported, the world metadata does not change. Made writable and
	// saved again: the change is read from the package's file at the end of the save and equals a fresh scan. Then saved with the package
	// offset table off (the default configuration), so the save writes no package structured metadata: the package is read from its file at
	// the end of the save, the entity is still listed with its structure but reads as unavailable (MetaDataUnreadable), and the world metadata
	// equals a fresh scan of the map.
	RunSubCheck(*this, TEXT("Parity.CommitOnSave.FailedSaveCommitsNothing"), [&]() -> bool
	{
		const FString MapPath = Folder / FString::Printf(TEXT("CommitOnSaveFailed_Map_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), verse::entity::StaticClass()).SetEntityName(TEXT("CommitOnSaveFailed_Entity")));
		UTEST_NOT_NULL("Entity placed", Entity);
		verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, verse::mesh_component::StaticClass()));
		UTEST_NOT_NULL("Mesh added", Mesh);
		SetInt64("TranslucencySortPriority", 1, *Mesh);
		UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("World metadata", WorldMetaData);
		WorldMetaData->FlushPendingPackageChanges();

		UPackage* Package = Entity->GetPackage();
		const FName PackageName = Package->GetFName();
		const FString Filename = FPackageName::LongPackageNameToFilename(PackageName.ToString(), Package == World->GetPackage() ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension());
		UObject* const Asset = Package == World->GetPackage() ? static_cast<UObject*>(World) : static_cast<UObject*>(Entity);
		const FSoftObjectPath EntityPath(Entity);
		auto RecordBytes = [WorldMetaData, &EntityPath]()
		{
			const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
			const FEntityMetaDataId Id = Store.FindEntity(EntityPath);
			if (!Store.IsValid(Id))
			{
				return TArray<uint8>();
			}
			for (const FMetadataRef& Ref : Store.GetMetadataRefs(Id))
			{
				if (Store.GetMetadataStruct(Ref) == FEntityMetaDataSavedRecord::StaticStruct())
				{
					return ValueBytes(*FEntityMetaDataSavedRecord::StaticStruct(), Store.GetMetadata(Ref));
				}
			}
			return TArray<uint8>();
		};
		const TArray<uint8> Before = RecordBytes();
		UTEST_TRUE("The entity has a record", !Before.IsEmpty());
		int32 NumStoreChanges = 0;
		const FDelegateHandle ChangedHandle = WorldMetaData->OnStoreChanged().AddLambda([&NumStoreChanges](const FEntityMetaDataStore&, const FEntityMetaDataChanges& Changes)
		{
			++NumStoreChanges;
		});
		const TWeakObjectPtr<UEntityWorldMetaData> WeakWorldMetaData(WorldMetaData);
		ON_SCOPE_EXIT
		{
			if (UEntityWorldMetaData* Alive = WeakWorldMetaData.Get())
			{
				Alive->OnStoreChanged().Remove(ChangedHandle);
			}
			FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*Filename, false);
			// The failed save leaves the file it wrote before the move to the read-only file in the project's saved folder, named after the package
			const FString SavedDir = FPaths::ProjectSavedDir();
			TArray<FString> TempFiles;
			IFileManager::Get().FindFiles(TempFiles, *(SavedDir / (FPackageName::GetShortName(PackageName) + TEXT("*.tmp"))), /*Files*/ true, /*Directories*/ false);
			for (const FString& TempFile : TempFiles)
			{
				IFileManager::Get().Delete(*(SavedDir / TempFile), /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
			}
		};

		auto SavePackage = [Package, Asset, &Filename]()
		{
			FSavePackageArgs Args;
			Args.TopLevelFlags = RF_Standalone;
			Args.Error = GWarn;
			return GEditor->SavePackage(Package, Asset, *Filename, Args);
		};

		// A failed save: the file is read-only
		SetInt64("TranslucencySortPriority", 2, *Mesh);
		Package->MarkPackageDirty();
		UTEST_TRUE("The entity's file is made read-only", FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*Filename, true));
		AddExpectedErrorPlain(TEXT("as it is read only!"), EAutomationExpectedErrorFlags::Contains, 1);
		AddExpectedErrorPlain(TEXT("Error saving '"), EAutomationExpectedErrorFlags::Contains, 0);
		{
			FSaveCapture Capture;
			TestFalse(TEXT("The save of a read-only file fails"), SavePackage());
			TestEqual(TEXT("A failed save reports no saved package"), Capture.NumSaved, 0);
		}
		WorldMetaData->FlushPendingPackageChanges();
		TestEqual(TEXT("A failed save changes nothing in the world metadata"), NumStoreChanges, 0);
		TestTrue(TEXT("A failed save leaves the record as it was"), RecordBytes() == Before);

		// The same save once the file is writable: applied at its end, from the file it wrote
		UTEST_TRUE("The entity's file is made writable", FPlatformFileManager::Get().GetPlatformFile().SetReadOnly(*Filename, false));
		{
			UTEST_TRUE("The save succeeds", SavePackage());
			TestTrue(TEXT("The successful save changed the world metadata at its end"), NumStoreChanges >= 1);
			TestTrue(TEXT("The record holds the change"), RecordBytes() != Before);
			TestFalse(TEXT("Its file was read at the end of its save"), WorldMetaData->GetStore().WasPackageGatheredLive(PackageName));
			const int32 ChangesAfterSave = NumStoreChanges;
			WorldMetaData->FlushPendingPackageChanges();
			TestEqual(TEXT("Nothing is left to apply once the save is applied"), NumStoreChanges, ChangesAfterSave);
		}
		{
			FEntityMetaDataStore Fresh;
			ScanAndComposeMap(MapPath, ClassMetaData, Fresh);
			CompareStores(*this, TEXT("World metadata after the applied save, against a fresh scan"), WorldMetaData->GetStore(), Fresh);
			CheckStoreEqualsFreshScan(*this, TEXT("World metadata after the applied save, composed"), *WorldMetaData, MapPath, ClassMetaData);
		}

		// A save that writes no package structured metadata: read from its file at the end of the save (the saving test settings turn the
		// offset table on; it is turned off here for this save only)
		IConsoleVariable* OffsetTable = IConsoleManager::Get().FindConsoleVariable(UE::EntityMetaData::Tests::Utils::SettingNames::PackageOffsetTable);
		UTEST_NOT_NULL("save.PackageOffsetTableEnabled exists", OffsetTable);
		{
			SetInt64("TranslucencySortPriority", 4, *Mesh);
			Package->MarkPackageDirty();
			OffsetTable->Set(false, ECVF_SetByCode);
			const bool bSaved = SavePackage();
			OffsetTable->Set(true, ECVF_SetByCode);
			UTEST_TRUE("The save without the offset table succeeds", bSaved);
			TestFalse(TEXT("The package was read from its file"), WorldMetaData->GetStore().WasPackageGatheredLive(PackageName));
			{
				const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
				const FEntityMetaDataId Id = Store.FindEntity(EntityPath);
				if (TestTrue(TEXT("Saved without the offset table: the entity is still listed"), Store.IsValid(Id)))
				{
					TestTrue(TEXT("Saved without the offset table: the entity reads as unavailable (MetaDataUnreadable)"), EnumHasAnyFlags(Store.GetEntityIssues(Id), EIssue::MetaDataUnreadable));
					TestEqual(TEXT("Saved without the offset table: the entity's package"), Store.GetPackageName(Id), PackageName);
				}
				FEntityMetaDataStore Fresh;
				ScanAndComposeMap(MapPath, ClassMetaData, Fresh);
				CompareStores(*this, TEXT("World metadata after the save without the offset table, against a fresh scan"), Store, Fresh);
			}
			UTEST_TRUE("Saved again with the offset table", SavePackage());
		}

		WorldMetaData->OnStoreChanged().Remove(ChangedHandle);
		return true;
	});

	// When what composing reads outside the store changes, the next compose of a world store composes every entity again, and the world
	// metadata reports every entity in the change set it broadcasts (OnStoreChanged, Updated), so that a listener holding composed values reads
	// them again; the ids stay valid (no OnStoreRebuilt). A map saved with a plain entity (no prefab) with a mesh, Plain:
	//   - the component record rules change (a module registering rules later, which a test hook stands in for): the generated structs and the
	//     class metadata's classes are dropped, and the world composes its instances of them again (OnClassesInvalidated), Plain included (its
	//     class lookup is cached too);
	//   - an input that nothing announces changes (the engine's placeholder support switched, or a property redirect registered at run time,
	//     which the test stands in for by changing the inputs the store was composed with), then a second entity is saved into the map: the
	//     save's compose composes the whole store again, and Plain, which the save did not change, is reported too.
	RunSubCheck(*this, TEXT("Parity.CommitOnSave.ComposeInputsChangeReportsEveryEntity"), [&]() -> bool
	{
		const FString MapPath = TestContent.GetPackagePath() / FString::Printf(TEXT("ComposeInputs_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UTEST_NOT_NULL("New blank map", World);
		UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), verse::entity::StaticClass()).SetEntityName(TEXT("ComposeInputs_Plain")));
		UTEST_NOT_NULL("Entity placed", Entity);
		verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, verse::mesh_component::StaticClass()));
		UTEST_NOT_NULL("Mesh added", Mesh);
		SetInt64("TranslucencySortPriority", 4, *Mesh);
		UTEST_TRUE("Map saved with its entity", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("World metadata", WorldMetaData);
		WorldMetaData->FlushPendingPackageChanges();
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		FEntityMetaDataId Plain;
		Store.ForEachEntity([&Store, &Plain](FEntityMetaDataId Id)
		{
			if (UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Store.GetRecord(Id).Name) == FName(TEXT("ComposeInputs_Plain")))
			{
				Plain = Id;
			}
		});
		UTEST_TRUE("The store holds the plain entity", Plain.IsSet());

		TArray<FEntityMetaDataChanges> Broadcasts;
		int32 NumRebuilt = 0;
		const FDelegateHandle ChangedHandle = WorldMetaData->OnStoreChanged().AddLambda([&Broadcasts](const FEntityMetaDataStore&, const FEntityMetaDataChanges& Changes) { Broadcasts.Add(Changes); });
		const FDelegateHandle RebuiltHandle = WorldMetaData->OnStoreRebuilt().AddLambda([&NumRebuilt](const FEntityMetaDataStore&) { ++NumRebuilt; });
		ON_SCOPE_EXIT
		{
			WorldMetaData->OnStoreChanged().Remove(ChangedHandle);
			WorldMetaData->OnStoreRebuilt().Remove(RebuiltHandle);
		};
		const int64 NumComposedBefore = UE::EntityMetaData::Tests::Hooks::GetWorkCounts().NumComposeDirty;
		// What a module registering record rules later does: the rules revision changes and the generated structs are dropped, which drops the
		// class metadata's classes (OnClassesInvalidated) and composes the world store again
		UE::EntityMetaData::Tests::Hooks::NotifyComponentRecordRulesChanged();
		const int32 NumComposed = int32(UE::EntityMetaData::Tests::Hooks::GetWorkCounts().NumComposeDirty - NumComposedBefore);
		AddInfo(FString::Printf(TEXT("After the record rules change: %d entities composed again (store of %d), %d OnStoreChanged broadcasts"), NumComposed, Store.Num(), Broadcasts.Num()));
		TestTrue(TEXT("The whole store is composed again"), NumComposed >= Store.Num());
		const bool bReported = Broadcasts.ContainsByPredicate([Plain](const FEntityMetaDataChanges& Changes) { return Changes.Updated.Contains(Plain); });
		TestTrue(TEXT("OnStoreChanged lists the plain entity, composed again, in Updated"), bReported);
		TestTrue(TEXT("The plain entity keeps its id"), Store.IsValid(Plain));

		// An input change nothing announces: the store's inputs no longer match what composing reads now
		Broadcasts.Reset();
		const_cast<FEntityMetaDataStore&>(Store).SetComposeInputsHash(Store.GetComposeInputsHash() ^ 2);
		verse::entity* Second = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), verse::entity::StaticClass()).SetEntityName(TEXT("ComposeInputs_Second")));
		UTEST_NOT_NULL("Second entity placed", Second);
		UTEST_TRUE("Map saved with the second entity", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		WorldMetaData->FlushPendingPackageChanges();
		const bool bReportedAfterSave = Broadcasts.ContainsByPredicate([Plain](const FEntityMetaDataChanges& Changes) { return Changes.Updated.Contains(Plain); });
		AddInfo(FString::Printf(TEXT("After the save with changed inputs: %d OnStoreChanged broadcasts"), Broadcasts.Num()));
		TestTrue(TEXT("The save's compose composed the whole store: Plain, which the save did not change, is listed in Updated"), bReportedAfterSave);
		TestTrue(TEXT("The plain entity still keeps its id"), Store.IsValid(Plain));
		TestEqual(TEXT("No OnStoreRebuilt: the ids stay valid"), NumRebuilt, 0);
		return true;
	});
	return true;
}

/**
 * Only the external entity packages of a world's entities are applied to its world metadata, as a full read (Refresh) reads only those: a
 * prefab saved into the folder named after the open map's package (MapPath/P_InFolder: a name the package watcher's name filter accepts)
 * is not applied, so its class default object and template entities do not become roots of the map's store. The map holds a plain entity and
 * Holder, which saves its owned entities in their own packages with one child, Kid: Kid's package is still applied. After the saves the world
 * metadata holds what a fresh scan of the saved map gives, and nothing of the prefab's package. Then Holder2 with Kid2, their packages applied
 * child first: Kid2's package is not applied while the store does not hold Holder2; then the map's package brings Holder2, which reads
 * Holder2's folder and so applies Kid2's package (UpdateStoreFromOwnedEntityPackages).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCommitOnSavePrefabInMapFolderTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.CommitOnSave.PrefabInMapFolderNotApplied", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataCommitOnSavePrefabInMapFolderTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::CommitOnSave;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("a prefab in the map's folder (its entities hold a BasicShapes_cube)")))
	{
		return true;
	}
	UClass* CubeClass = LoadClass<verse::mesh_component>(nullptr, TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube"));
	UTEST_NOT_NULL("The cube mesh class is available", CubeClass);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("MapFolder"));
	const FString Folder = TestContent.GetPackagePath();
	const FString MapPath = Folder / FString::Printf(TEXT("MapFolder_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
	const FString PrefabPackageName = MapPath / TEXT("P_InFolder");

	// The map, saved empty first so that its entities' packages nest under it: a plain entity with a mesh, and Holder saving its owned
	// entities in their own packages, with its child Kid
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("New blank map", World);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* Plain = UE::SceneGraphAPI::CreateEntity(RootOfLevel(World), verse::entity::StaticClass(), FName(TEXT("Plain")));
	UTEST_NOT_NULL("Plain placed", Plain);
	verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Plain, verse::mesh_component::StaticClass()));
	UTEST_NOT_NULL("Plain's mesh added", Mesh);
	SetInt64("TranslucencySortPriority", 4, *Mesh);
	verse::entity* Holder = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), verse::entity::StaticClass()).SetEntityName(TEXT("Holder")));
	UTEST_NOT_NULL("Holder placed", Holder);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Holder);
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Holder, true);
	verse::entity* Kid = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(Holder, verse::entity::StaticClass()).SetEntityName(TEXT("Kid")));
	UTEST_NOT_NULL("Kid placed", Kid);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Kid);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	Holder = UE::EntityMetaData::Tests::GymLookup::FindChildEntity(RootOfLevel(World), FName(TEXT("Holder")));
	Kid = Holder != nullptr ? UE::EntityMetaData::Tests::GymLookup::FindChildEntity(Holder, FName(TEXT("Kid"))) : nullptr;
	UTEST_NOT_NULL("Kid is in the saved map", Kid);
	UTEST_TRUE("Kid's own package saved", UEditorLoadingAndSavingUtils::SavePackages({ Kid->GetPackage() }, /*bOnlyDirty*/ false));
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata", WorldMetaData);
	WorldMetaData->FlushPendingPackageChanges();

	// A prefab made from an entity of the map and saved into the folder of the map's package, the map left open; the entity is then taken off
	// the map again, unsaved
	verse::entity* PRoot = UE::SceneGraphAPI::CreateEntity(RootOfLevel(World), verse::entity::StaticClass(), FName(TEXT("PRoot")));
	UTEST_NOT_NULL("P's root placed", PRoot);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(PRoot);
	verse::entity* Body = UE::SceneGraphAPI::CreateEntity(PRoot, verse::entity::StaticClass(), FName(TEXT("Body")));
	UTEST_NOT_NULL("P's child placed", Body);
	UE::SceneGraphAPI::CreateComponent(Body, CubeClass);
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("P_InFolder"), PrefabPackageName);
	UTEST_NOT_NULL("P was created empty", Prefab);
	// The conversion replaces PRoot with an instance of P, under the same name (with the suffix the creation added): that instance is the
	// entity taken off the map
	verse::entity* PInstance = UE::SceneGraphUtil::CreatePrefabFromEntity(PRoot, Prefab);
	UTEST_NOT_NULL("P was made", PInstance);
	UE::SceneGraphAPI::RemoveOwnedEntity(RootOfLevel(World), PInstance);
	UTEST_FALSE("P's instance is off the map", RootOfLevel(World)->GetEntities().ContainsByPredicate([PInstance](const auto& Child) { return &*Child == PInstance; }));
	TestTrue(TEXT("The package watcher's name filter accepts the prefab's package"), WorldMetaData->IsWorldEntityPackage(FName(*PrefabPackageName)));
	UTEST_TRUE("P was saved into the map's folder", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
	WorldMetaData->FlushPendingPackageChanges();

	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	TArray<FString> PrefabPaths;
	Store.ForEachEntity([&Store, &PrefabPaths, &PrefabPackageName](FEntityMetaDataId Id)
	{
		const FString Path = Store.GetEntityPath(Id).ToString();
		if (Path.StartsWith(PrefabPackageName + TEXT(".")))
		{
			PrefabPaths.Add(Path);
		}
	});
	AddInfo(FString::Printf(TEXT("World store after the prefab's save: %d entities; from the prefab's package: %s."), Store.Num(), PrefabPaths.IsEmpty() ? TEXT("none") : *FString::Join(PrefabPaths, TEXT(", "))));
	TestTrue(TEXT("The world store holds no entity of the prefab saved into the map's folder"), PrefabPaths.IsEmpty());
	TestFalse(TEXT("The world store owns no record of the prefab's package"), Store.HasPackage(FName(*PrefabPackageName)));
	// Entity names carry a unique suffix: the leaf of Kid is Kid_<suffix>
	auto HasExternalEntity = [](const FEntityMetaDataStore& InStore, const TCHAR* BaseName)
	{
		bool bFound = false;
		InStore.ForEachEntity([&InStore, &bFound, BaseName](FEntityMetaDataId Id)
		{
			const FString Path = InStore.GetEntityPath(Id).ToString();
			int32 LastDot = INDEX_NONE;
			bFound |= Path.FindLastChar(TEXT('.'), LastDot) && Path.Mid(LastDot + 1).StartsWith(FString(BaseName) + TEXT("_")) && InStore.GetRecord(Id).bExternalPackage;
		});
		return bFound;
	};
	TestTrue(TEXT("Kid, saved in its own package, is in the world store"), HasExternalEntity(Store, TEXT("Kid")));

	FEntityMetaDataStore Fresh;
	ScanAndComposeMap(MapPath, ClassMetaData, Fresh);
	CompareStores(*this, TEXT("World metadata after the saves, against a fresh scan of the saved map"), Store, Fresh);
	CheckStoreEqualsFreshScan(*this, TEXT("World metadata after the saves, composed"), *WorldMetaData, MapPath, ClassMetaData);

	// Holder2, saving its owned entities in their own packages, with Kid2, saved as the editor saves them (the map's package, then the packages
	// of its owned entities). Then the packages applied the other way round, as a save of several packages may report them: the store first
	// forgets both, Kid2's package is applied while the store does not hold Holder2 (not applied), then the map's: Holder2 arrives saving its
	// owned entities in their own packages, which reads its folder and so applies Kid2's package.
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* Holder2 = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), verse::entity::StaticClass()).SetEntityName(TEXT("Holder2")));
	UTEST_NOT_NULL("Holder2 placed", Holder2);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Holder2);
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Holder2, true);
	verse::entity* Kid2 = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(Holder2, verse::entity::StaticClass()).SetEntityName(TEXT("Kid2")));
	UTEST_NOT_NULL("Kid2 placed", Kid2);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Kid2);
	UTEST_TRUE("Map saved with Holder2", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata after the map's save", WorldMetaData);
	WorldMetaData->FlushPendingPackageChanges();
	Holder2 = UE::EntityMetaData::Tests::GymLookup::FindChildEntity(RootOfLevel(World), FName(TEXT("Holder2")));
	Kid2 = Holder2 != nullptr ? UE::EntityMetaData::Tests::GymLookup::FindChildEntity(Holder2, FName(TEXT("Kid2"))) : nullptr;
	UTEST_NOT_NULL("Kid2 is in the saved map", Kid2);
	TestTrue(TEXT("Saved in order: Kid2 is in the world store"), HasExternalEntity(WorldMetaData->GetStore(), TEXT("Kid2")));
	const FName MapPackageName(*MapPath);
	const FName Kid2PackageName = Kid2->GetPackage()->GetFName();
	FString MapFilename;
	FString Kid2Filename;
	UTEST_TRUE("The map's file exists", FPackageName::DoesPackageExist(MapPath, &MapFilename));
	UTEST_TRUE("Kid2's file exists", FPackageName::DoesPackageExist(Kid2PackageName.ToString(), &Kid2Filename));
	WorldMetaData->UpdateStoreForDeletedPackage(Kid2PackageName);
	WorldMetaData->UpdateStoreForDeletedPackage(MapPackageName);
	WorldMetaData->UpdateStoreFromSavedPackage(Kid2PackageName, Kid2Filename);
	TestFalse(TEXT("Kid2's package is not applied while the store does not hold Holder2"), HasExternalEntity(WorldMetaData->GetStore(), TEXT("Kid2")));
	WorldMetaData->UpdateStoreFromSavedPackage(MapPackageName, MapFilename);
	TestTrue(TEXT("Kid2 is in the world store once Holder2 is"), HasExternalEntity(WorldMetaData->GetStore(), TEXT("Kid2")));
	FEntityMetaDataStore FreshAfterHolder2;
	ScanAndComposeMap(MapPath, ClassMetaData, FreshAfterHolder2);
	CompareStores(*this, TEXT("World metadata after Kid2's package then the map's were applied, against a fresh scan of the saved map"), WorldMetaData->GetStore(), FreshAfterHolder2);
	CheckStoreEqualsFreshScan(*this, TEXT("World metadata after Kid2's package then the map's were applied, composed"), *WorldMetaData, MapPath, ClassMetaData);
	return true;
}

/**
 * A save that makes entities save their owned entities in their own packages applies, after the saved package, the packages already in each such
 * owner's folder (UE::EntityMetaData::UpdateStoreFromOwnedEntityPackages), instead of reading the whole world again: the world store then equals a fresh
 * scan of the saved map, the change set names only the entities that moved into their own packages (Removed under their old ids, Added under new
 * ones), and the other entities keep their ids. Shown with a map holding a plain entity Plain, HolderA (children KidA and KidB), HolderB
 * (child KidC), HolderC (child KidD), and Nest, whose child Sub has a child Leaf:
 * - (1) HolderA, HolderB, Nest and Sub turn to saving their owned entities in their own packages, saved in one Save All (two owners, a
 *   nested owner); the folder of an owner follows the engine's package naming (GetOwnedEntityPackageFolder against
 *   UE::EntityPackage::GetEntityPackageName);
 * - (2) HolderC's child KidD saved before the map that makes HolderC an owner;
 * - (3) an owner kept inside an external package: HolderD saves KidE in its own package, KidE keeps MidE in that package, MidE saves LeafE
 *   in its own: LeafE's package is in MidE's folder as the engine names it, a fresh scan finds LeafE there (its parent MidE, its own
 *   package), and a redirector saved in HolderD's folder (what renaming KidE leaves) is read and not applied; the fresh scan reads every
 *   package file of the map, and only those.
 * The comparison guards that the folders are read, and read after the saved package that makes the owners.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCommitOnSaveOwnerFolderTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.CommitOnSave.ExternalizeReadsOwnerFolder", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataCommitOnSaveOwnerFolderTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::CommitOnSave;
	using UE::EntityMetaData::Tests::GymLookup::FindChildEntity;
	const TCHAR* FolderName = TEXT("OwnerFolder");
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, FolderName);
	const FString Folder = TestContent.GetPackagePath();
	const FString MapPath = Folder / FString::Printf(TEXT("OwnerFolder_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8));
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	auto Place = [](verse::entity* Parent, const TCHAR* Name) -> verse::entity*
	{
		if (Parent == nullptr)
		{
			return nullptr;
		}
		verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(Parent, verse::entity::StaticClass()).SetEntityName(Name));
		if (Entity != nullptr)
		{
			UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Entity);
		}
		return Entity;
	};
	verse::entity* Root = RootOfLevel(World);
	UTEST_NOT_NULL("Plain placed", Place(Root, TEXT("Plain")));
	verse::entity* Holder = Place(Root, TEXT("HolderA"));
	verse::entity* Holder2 = Place(Root, TEXT("HolderB"));
	verse::entity* Holder3 = Place(Root, TEXT("HolderC"));
	verse::entity* Nest = Place(Root, TEXT("Nest"));
	verse::entity* Sub = Place(Nest, TEXT("Sub"));
	UTEST_TRUE("Owners placed", Holder != nullptr && Holder2 != nullptr && Holder3 != nullptr && Sub != nullptr);
	UTEST_TRUE("Children placed", Place(Holder, TEXT("KidA")) != nullptr && Place(Holder, TEXT("KidB")) != nullptr && Place(Holder2, TEXT("KidC")) != nullptr && Place(Holder3, TEXT("KidD")) != nullptr && Place(Sub, TEXT("Leaf")) != nullptr);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata", WorldMetaData);
	WorldMetaData->FlushPendingPackageChanges();
	Root = RootOfLevel(World);
	const FSoftObjectPath PlainPath(FindChildEntity(Root, FName(TEXT("Plain"))));
	const FEntityMetaDataId PlainId = WorldMetaData->GetStore().FindEntity(PlainPath);
	UTEST_TRUE("Plain is in the world store", PlainId.IsSet());

	TArray<FEntityMetaDataId> Removed;
	TArray<FEntityMetaDataId> Added;
	const TWeakObjectPtr<UEntityWorldMetaData> WeakWorldMetaData(WorldMetaData);
	const FDelegateHandle ChangedHandle = WorldMetaData->OnStoreChanged().AddLambda([&Removed, &Added](const FEntityMetaDataStore&, const FEntityMetaDataChanges& Changes)
	{
		Removed.Append(Changes.Removed);
		Added.Append(Changes.Added);
	});
	ON_SCOPE_EXIT
	{
		if (UEntityWorldMetaData* Alive = WeakWorldMetaData.Get())
		{
			Alive->OnStoreChanged().Remove(ChangedHandle);
		}
	};

	// (1) Two owners and a nested owner in one Save All
	{
		Holder = FindChildEntity(Root, FName(TEXT("HolderA")));
		Holder2 = FindChildEntity(Root, FName(TEXT("HolderB")));
		Nest = FindChildEntity(Root, FName(TEXT("Nest")));
		Sub = Nest != nullptr ? FindChildEntity(Nest, FName(TEXT("Sub"))) : nullptr;
		UTEST_TRUE("Owners found in the saved map", Holder != nullptr && Holder2 != nullptr && Sub != nullptr);
		TArray<FString> Owners = { FSoftObjectPath(Holder).ToString(), FSoftObjectPath(Holder2).ToString(), FSoftObjectPath(Nest).ToString() };
		const TMap<FEntityMetaDataId, FString> PathsBefore = PathsById(WorldMetaData->GetStore());
		for (verse::entity* Owner : { Holder, Holder2, Nest, Sub })
		{
			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Owner, true);
		}
		Removed.Reset();
		Added.Reset();
		UTEST_TRUE("Save All", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
		World = GEditor->GetEditorWorldContext().World();
		WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("World metadata after the save", WorldMetaData);
		WorldMetaData->FlushPendingPackageChanges();
		CheckStoreEqualsFreshScan(*this, TEXT("Two owners and a nested owner in one save"), *WorldMetaData, MapPath, ClassMetaData);
		TestTrue(TEXT("Plain keeps its id"), WorldMetaData->GetStore().FindEntity(PlainPath) == PlainId && WorldMetaData->GetStore().IsValid(PlainId));
		for (const FEntityMetaDataId Id : Removed) //-V1078
		{
			const FString* Path = PathsBefore.Find(Id);
			TestTrue(*FString::Printf(TEXT("Removed '%s' is an entity below one of the new owners"), Path != nullptr ? **Path : TEXT("<unknown id>")), Path != nullptr && Owners.ContainsByPredicate([Path](const FString& Owner) { return Path->StartsWith(Owner + TEXT(".")); }));
		}
		TestTrue(TEXT("The entities that moved into their own packages are reported"), !Removed.IsEmpty() && !Added.IsEmpty());

		// The engine's package naming for the owned entities, mirrored by the folder read
		Root = RootOfLevel(World);
		verse::entity* LiveHolder = FindChildEntity(Root, FName(TEXT("HolderA")));
		verse::entity* LiveKid = LiveHolder != nullptr ? FindChildEntity(LiveHolder, FName(TEXT("KidA"))) : nullptr;
		verse::entity* LiveNest = FindChildEntity(Root, FName(TEXT("Nest")));
		verse::entity* LiveSub = LiveNest != nullptr ? FindChildEntity(LiveNest, FName(TEXT("Sub"))) : nullptr;
		verse::entity* LiveLeaf = LiveSub != nullptr ? FindChildEntity(LiveSub, FName(TEXT("Leaf"))) : nullptr;
		UTEST_NOT_NULL("Kid1 found", LiveKid);
		UTEST_NOT_NULL("Kid1 and Leaf found", LiveLeaf);
		const FName RootPackageName(*MapPath);
		for (const TPair<verse::entity*, verse::entity*>& OwnerAndChild : { TPair<verse::entity*, verse::entity*>(LiveHolder, LiveKid), TPair<verse::entity*, verse::entity*>(LiveSub, LiveLeaf) })
		{
			const FString Mirrored = GetOwnedEntityPackageFolder(WorldMetaData->GetStore(), WorldMetaData->GetStore().FindEntity(FSoftObjectPath(OwnerAndChild.Key)), RootPackageName) / OwnerAndChild.Value->GetName();
			TestEqual(*FString::Printf(TEXT("The package of '%s' is in its owner's folder as the engine names it"), *OwnerAndChild.Value->GetName()), Mirrored, UE::EntityPackage::GetEntityPackageName(OwnerAndChild.Value));
		}
	}

	// (2) HolderC's child saved before the map that makes HolderC an owner
	{
		Root = RootOfLevel(World);
		Holder3 = FindChildEntity(Root, FName(TEXT("HolderC")));
		UTEST_NOT_NULL("Holder3 found", Holder3);
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Holder3, true);
		verse::entity* Kid3 = FindChildEntity(Holder3, FName(TEXT("KidD")));
		UTEST_NOT_NULL("Kid3 found", Kid3);
		UTEST_TRUE("Kid3's package saved first", UEditorLoadingAndSavingUtils::SavePackages({ Kid3->GetPackage() }, /*bOnlyDirty*/ false));
		UTEST_TRUE("Then the rest", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
		World = GEditor->GetEditorWorldContext().World();
		WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("World metadata after the second save", WorldMetaData);
		WorldMetaData->FlushPendingPackageChanges();
		CheckStoreEqualsFreshScan(*this, TEXT("Children saved before their owner"), *WorldMetaData, MapPath, ClassMetaData);
	}

	// (3) An owner kept inside an external package, and a redirector in an owner's folder
	{
		Root = RootOfLevel(World);
		verse::entity* Holder4 = Place(Root, TEXT("HolderD"));
		verse::entity* KidE = Place(Holder4, TEXT("KidE"));
		verse::entity* MidE = Place(KidE, TEXT("MidE"));
		UTEST_TRUE("HolderD, KidE, MidE and LeafE placed", MidE != nullptr && Place(MidE, TEXT("LeafE")) != nullptr);
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Holder4, true);
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(MidE, true);
		UTEST_TRUE("Save All with the nested owner", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
		World = GEditor->GetEditorWorldContext().World();
		WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("World metadata after the third save", WorldMetaData);
		WorldMetaData->FlushPendingPackageChanges();

		Root = RootOfLevel(World);
		Holder4 = FindChildEntity(Root, FName(TEXT("HolderD")));
		KidE = Holder4 != nullptr ? FindChildEntity(Holder4, FName(TEXT("KidE"))) : nullptr;
		MidE = KidE != nullptr ? FindChildEntity(KidE, FName(TEXT("MidE"))) : nullptr;
		verse::entity* LeafE = MidE != nullptr ? FindChildEntity(MidE, FName(TEXT("LeafE"))) : nullptr;
		UTEST_NOT_NULL("KidE found after the save", KidE);
		UTEST_NOT_NULL("MidE found after the save", MidE);
		UTEST_NOT_NULL("HolderD, KidE, MidE and LeafE found after the save", LeafE);
		UTEST_TRUE("KidE is saved in its own package", KidE->GetPackage() != World->GetPackage());
		TestEqual(TEXT("MidE stays in KidE's package"), MidE->GetPackage(), KidE->GetPackage());
		TestTrue(TEXT("LeafE is saved in its own package"), LeafE->GetPackage() != KidE->GetPackage() && LeafE->GetPackage() != World->GetPackage());
		const FName RootPackageName(*MapPath);
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		TestEqual(TEXT("The package of LeafE is in MidE's folder as the engine names it"), GetOwnedEntityPackageFolder(Store, Store.FindEntity(FSoftObjectPath(MidE)), RootPackageName) / LeafE->GetName(), UE::EntityPackage::GetEntityPackageName(LeafE));
		CheckStoreEqualsFreshScan(*this, TEXT("An owner kept inside an external package"), *WorldMetaData, MapPath, ClassMetaData);

		// What renaming KidE would leave in HolderD's folder: a redirector under the old name
		const FString HolderFolder = GetOwnedEntityPackageFolder(Store, Store.FindEntity(FSoftObjectPath(Holder4)), RootPackageName);
		UTEST_FALSE("HolderD's folder is known", HolderFolder.IsEmpty());
		const FString RedirectorPackageName = HolderFolder / TEXT("RenamedKidE");
		{
			UPackage* RedirectorPackage = CreatePackage(*RedirectorPackageName);
			RedirectorPackage->MarkAsFullyLoaded();
			UObjectRedirector* Redirector = NewObject<UObjectRedirector>(RedirectorPackage, TEXT("RenamedKidE"), RF_Public | RF_Standalone);
			// Any public destination: the scan only looks at the class
			Redirector->DestinationObject = LoadObject<UObject>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Standalone;
			SaveArgs.Error = GWarn;
			const FString RedirectorFilename = FPackageName::LongPackageNameToFilename(RedirectorPackageName, FPackageName::GetAssetPackageExtension());
			const bool bRedirectorSaved = GEditor->SavePackage(RedirectorPackage, Redirector, *RedirectorFilename, SaveArgs);
			Redirector->ClearFlags(RF_Standalone);
			UTEST_TRUE("The redirector is saved in HolderD's folder", bRedirectorSaved);
		}
		WorldMetaData->FlushPendingPackageChanges();

		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Fresh;
		FScanResult ScanResult;
		UTEST_TRUE("The saved map is scanned", ScanPackageMetaData(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), RootPackageName, Options, Fresh, &ScanResult));
		TArray<FString> PackageFiles;
		IFileManager::Get().FindFilesRecursive(PackageFiles, *FPackageName::LongPackageNameToFilename(MapPath), *(TEXT("*") + FPackageName::GetAssetPackageExtension()), /*Files*/ true, /*Directories*/ false);
		TestEqual(TEXT("The scan opens the map and every package file of its folder, the redirector included"), ScanResult.NumPackagesRead, PackageFiles.Num() + 1);
		TestFalse(TEXT("The redirector is not applied"), Fresh.HasPackage(FName(*RedirectorPackageName)));
		const FEntityMetaDataId FreshLeaf = Fresh.FindEntity(FSoftObjectPath(LeafE));
		if (TestTrue(TEXT("The fresh scan finds LeafE through MidE's folder"), Fresh.IsValid(FreshLeaf)))
		{
			const FEntityMetaDataId FreshParent = Fresh.GetParent(FreshLeaf);
			TestEqual(TEXT("LeafE's parent is MidE"), Fresh.IsValid(FreshParent) ? Fresh.GetEntityPath(FreshParent).ToString() : FString(), FSoftObjectPath(MidE).ToString());
			TestEqual(TEXT("LeafE's package is its own"), Fresh.GetPackageName(FreshLeaf), LeafE->GetPackage()->GetFName());
		}
		CheckStoreEqualsFreshScan(*this, TEXT("A redirector in an owner's folder"), *WorldMetaData, MapPath, ClassMetaData);
	}
	return true;
}

/**
 * A prefab's package saved in the prefab's folder alone (a template entity saved in its own package, which the prefab's scan reads too)
 * drops the prefab's cached class metadata, as a save of the prefab's own package does. Shown with a prefab P whose root saves its children
 * in their own packages, with a child X whose mesh has sort priority 1, and an instance I of P placed in a map:
 * - X's sort priority changed to 5 and only X's package saved: I's X reads 5 (the new value);
 * - X removed and only the packages in P's folder saved: I no longer lists X.
 * The tests' prefab saves notify the watcher's changes (UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges) instead of
 * invalidating by hand. The test guards that a package below a cached prefab's folder counts as a change of that prefab: with only the
 * cached packages themselves counted, the old value 1, then X, would still read valid.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCommitOnSavePrefabFolderTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.CommitOnSave.PrefabFolderPackageSavedAlone", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataCommitOnSavePrefabFolderTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::CommitOnSave;
	using UE::EntityMetaData::Tests::GymLookup::FindChildEntity;
	const TCHAR* FolderName = TEXT("PrefabFolder");
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};
	AddExpectedErrorPlain(TEXT("Failed import for"), EAutomationExpectedErrorFlags::Contains, -1);

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, FolderName);
	const FString Folder = TestContent.GetPackagePath();
	const FString PPackage = Folder / TEXT("Folder_P");
	UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Folder_P"), PPackage);
	UTEST_NOT_NULL("P created", P);
	verse::entity* PRoot = Cast<verse::entity>(P->GeneratedClass->GetDefaultObject());
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(PRoot, true);
	verse::entity* X = UE::SceneGraphAPI::CreateEntity(PRoot, verse::entity::StaticClass(), FName(TEXT("X")));
	UTEST_NOT_NULL("P's X", X);
	verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(X, verse::mesh_component::StaticClass()));
	UTEST_NOT_NULL("X's mesh", Mesh);
	SetInt64("TranslucencySortPriority", 1, *Mesh);
	const FName XName = X->GetFName();
	{
		FKismetEditorUtilities::CompileBlueprint(P, EBlueprintCompileOptions::SkipSave);
		TArray<UPackage*> Packages = { P->GetPackage() };
		for (TObjectIterator<UPackage> It; It; ++It)
		{
			if (*It != P->GetPackage() && It->IsDirty() && It->GetName().StartsWith(PPackage + TEXT("/")))
			{
				Packages.Add(*It);
			}
		}
		UTEST_TRUE("P saved", UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ false));
		UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	}

	const FString MapPath = Folder / TEXT("Folder_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(P->GeneratedClass)).SetEntityName(TEXT("Folder_Instance")));
	UTEST_NOT_NULL("Instance placed", Instance);
	const FSoftObjectPath InstancePath(Instance);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));

	// I.X's sort priority as the class metadata holds it now (cached), from a fresh read of the map; INDEX_NONE without I.X
	auto ReadX = [this, ClassMetaData, &MapPath, &InstancePath, XName]()
	{
		FEntityMetaDataStore Store;
		ScanAndComposeMap(MapPath, ClassMetaData, Store);
		const FEntityMetaDataId Id = Store.FindEntity(InstancePath);
		if (!Id.IsSet())
		{
			return int64(-2);
		}
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const Read::FResolvedEntityId Child = Tree->FindChild(Tree->FindByStoreEntity(Id), XName);
		if (Child.IsSet())
		{
			FEntityMetaDataMeshComponentValues Visualization;
			const Read::FReadResult Read = Read::ReadComponentValues(*Tree, Child, Visualization);
			return Read.Status == Read::EReadStatus::Valid ? int64(Visualization.TranslucencySortPriority) : int64(-3);
		}
		return int64(INDEX_NONE);
	};
	TestEqual(TEXT("Before: I.X reads P's sort priority"), ReadX(), int64(1));

	// X's value changed, X's package saved alone
	verse::entity* LiveX = FindChildEntity(Cast<verse::entity>(P->GeneratedClass->GetDefaultObject()), FName(TEXT("X")));
	UTEST_NOT_NULL("X in P", LiveX);
	verse::mesh_component* LiveMesh = LiveX != nullptr ? FindComponent<verse::mesh_component>(*LiveX) : nullptr;
	UTEST_NOT_NULL("X's mesh in P", LiveMesh);
	LiveMesh->Modify();
	SetInt64("TranslucencySortPriority", 5, *LiveMesh);
	UTEST_TRUE("X's package saved alone", UEditorLoadingAndSavingUtils::SavePackages({ LiveX->GetPackage() }, /*bOnlyDirty*/ false));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	TestEqual(TEXT("X's package saved alone: I.X reads the new sort priority"), ReadX(), int64(5));

	// X removed, only the packages in P's folder saved
	UTEST_TRUE("X removed from P", UE::SceneGraphAPI::RemoveOwnedEntity(Cast<verse::entity>(P->GeneratedClass->GetDefaultObject()), LiveX));
	TArray<UPackage*> Externals;
	for (TObjectIterator<UPackage> It; It; ++It)
	{
		if (It->IsDirty() && It->GetName().StartsWith(PPackage + TEXT("/")))
		{
			Externals.Add(*It);
		}
	}
	UTEST_TRUE("The packages in P's folder saved alone", !Externals.IsEmpty() && UEditorLoadingAndSavingUtils::SavePackages(Externals, /*bOnlyDirty*/ false));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	TestEqual(TEXT("X removed: the instance no longer lists X"), ReadX(), int64(INDEX_NONE));
	return true;
}

/**
 * A package saved without entity metadata (entity metadata off: no marker, FEntityMetaDataPackageMarker) has every entity flagged
 * MetaDataUnreadable, so an entity with no record of its own does not read its prefab's values as valid: prefab P (with a child C) saved with
 * entity metadata; a map whose level root saves its entities in their own packages, holding an instance I of P (with a child D the map adds,
 * which P's template does not have) and a plain entity E, saved with entity metadata off. After a Refresh and after an in-session save with
 * entity metadata off, I, I.C, I.D and E read MetaDataUnreadable; I.D is kept (not TemplateChildMissing: without its record, whether the map
 * added it is unknown) and reads Unavailable with BaseUnavailable; each package read is logged as saved without entity metadata once, at
 * Verbose, and nothing about it with a Warning (not one per entity). Then I saves its owned entities in their own packages and everything is
 * saved with entity metadata on: I.C, untouched and alone in its package (no record), reads valid, and so does I.D (its record says the map
 * added it).
 * The test guards that a package without the marker is not read as written with entity metadata, that no Warning is logged for each entity
 * of such a package, and that a child such a package adds under an instance is not dropped as if loading did not create it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCommitOnSaveWithoutMetaDataTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.CommitOnSave.SavedWithoutMetaData", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataCommitOnSaveWithoutMetaDataTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::CommitOnSave;
	using UE::EntityMetaData::Tests::GymLookup::FindChildEntity;
	const TCHAR* FolderName = TEXT("WithoutMarker");
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, FolderName);
	const FString Folder = TestContent.GetPackagePath();
	UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Marker_P"), Folder / TEXT("Marker_P"));
	UTEST_NOT_NULL("P created", P);
	UE::SceneGraphAPI::CreateEntity(Cast<verse::entity>(P->GeneratedClass->GetDefaultObject()), verse::entity::StaticClass(), FName(TEXT("C")));
	UTEST_TRUE("P saved with entity metadata", UE::EntityMetaData::Tests::Utils::SavePrefab(*P));

	const FString MapPath = Folder / TEXT("Marker_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(RootOfLevel(World), true);
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(P->GeneratedClass)).SetEntityName(TEXT("Marker_I")));
	verse::entity* Plain = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), verse::entity::StaticClass()).SetEntityName(TEXT("Marker_E")));
	UTEST_NOT_NULL("I placed", Instance);
	UTEST_NOT_NULL("I and E placed", Plain);
	const FName AddedName(TEXT("Marker_D"));
	// Never null (TNotNull): found again by name below
	UE::SceneGraphAPI::CreateEntity(Instance, verse::entity::StaticClass(), AddedName);
	verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Plain, verse::mesh_component::StaticClass()));
	UTEST_NOT_NULL("E's mesh", Mesh);
	SetInt64("TranslucencySortPriority", 2, *Mesh);
	{
		const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar WithoutMetaData(UE::EntityMetaData::Tests::Utils::SettingNames::PackageStructuredMetadata, false);
		UTEST_TRUE("Entity metadata off", WithoutMetaData.CheckApplied(*this));
		UTEST_TRUE("Map saved without entity metadata", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
	}
	World = GEditor->GetEditorWorldContext().World();
	Instance = FindChildEntity(RootOfLevel(World), FName(TEXT("Marker_I")));
	Plain = FindChildEntity(RootOfLevel(World), FName(TEXT("Marker_E")));
	verse::entity* Child = Instance != nullptr ? FindChildEntity(Instance, FName(TEXT("C"))) : nullptr;
	verse::entity* Added = Instance != nullptr ? FindChildEntity(Instance, AddedName) : nullptr;
	UTEST_NOT_NULL("I found", Instance);
	UTEST_NOT_NULL("I.C found", Child);
	UTEST_NOT_NULL("I.D found", Added);
	UTEST_NOT_NULL("I, I.C, I.D and E found", Plain);
	TestTrue(TEXT("E is saved in its own package"), Plain->IsPackageExternal());
	const FSoftObjectPath InstancePath(Instance);
	const FSoftObjectPath ChildPath(Child);
	const FSoftObjectPath AddedPath(Added);
	const FSoftObjectPath PlainPath(Plain);
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata", WorldMetaData);

	auto CheckFlagged = [this, &WorldMetaData, &InstancePath, &ChildPath, &AddedPath, &PlainPath, ClassMetaData, AddedName](const TCHAR* Label, bool bChildFlagged)
	{
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		// The scenario: I.D has no record of its own the scan could use, and P's template has no child of its name
		const FEntityMetaDataId AddedId = Store.FindEntity(AddedPath);
		TestTrue(*FString::Printf(TEXT("%s: I.D has no record of its own"), Label), AddedId.IsSet() && Store.FindMetadata<FEntityMetaDataSavedRecord>(AddedId) == nullptr);
		CheckAddedChild(*this, *FString::Printf(TEXT("%s: I.D"), Label), Store, ClassMetaData, InstancePath, AddedPath, AddedName, /*bInUnknown*/ true);
		for (const TPair<const TCHAR*, FSoftObjectPath>& Entity : { TPair<const TCHAR*, FSoftObjectPath>(TEXT("I"), InstancePath), TPair<const TCHAR*, FSoftObjectPath>(TEXT("I.C"), ChildPath), TPair<const TCHAR*, FSoftObjectPath>(TEXT("I.D"), AddedPath), TPair<const TCHAR*, FSoftObjectPath>(TEXT("E"), PlainPath) })
		{
			const FEntityMetaDataId Id = Store.FindEntity(Entity.Value);
			if (!TestTrue(*FString::Printf(TEXT("%s: %s is in the world store"), Label, Entity.Key), Id.IsSet()))
			{
				continue;
			}
			const bool bExpected = Entity.Value != ChildPath || bChildFlagged;
			TestEqual(*FString::Printf(TEXT("%s: %s MetaDataUnreadable (issues: %s)"), Label, Entity.Key, *LexToString(Store.GetEntityIssues(Id))), EnumHasAnyFlags(Store.GetEntityIssues(Id), EIssue::MetaDataUnreadable), bExpected);
		}
	};
	const FString PlainPackage = Plain->GetPackage()->GetName();
	{
		FCapturedMetaDataLog Log;
		WorldMetaData->Refresh();
		CheckSavedWithoutMetaDataLogged(*this, TEXT("The Refresh"), Log.TakeLines(), PlainPackage);
	}
	CheckFlagged(TEXT("After a Refresh"), true);

	TUniquePtr<FCapturedMetaDataLog> SaveLog = MakeUnique<FCapturedMetaDataLog>();
	{
		const UE::EntityMetaData::Tests::Utils::FScopedBoolCVar WithoutMetaData(UE::EntityMetaData::Tests::Utils::SettingNames::PackageStructuredMetadata, false);
		Mesh = FindComponent<verse::mesh_component>(*Plain);
		UTEST_NOT_NULL("E's mesh found", Mesh);
		Mesh->Modify();
		SetInt64("TranslucencySortPriority", 3, *Mesh);
		UTEST_TRUE("E saved without entity metadata", UEditorLoadingAndSavingUtils::SavePackages({ Plain->GetPackage() }, /*bOnlyDirty*/ false));
	}
	WorldMetaData->FlushPendingPackageChanges();
	CheckSavedWithoutMetaDataLogged(*this, TEXT("The in-session save"), SaveLog->TakeLines(), PlainPackage);
	SaveLog.Reset();
	CheckFlagged(TEXT("After an in-session save"), true);

	// I.C alone in its own package, saved with entity metadata on: written, read valid (it has no record of its own)
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Instance, true);
	UTEST_TRUE("Saved with entity metadata", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
	World = GEditor->GetEditorWorldContext().World();
	WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata after the save", WorldMetaData);
	WorldMetaData->Refresh();
	Instance = FindChildEntity(RootOfLevel(World), FName(TEXT("Marker_I")));
	Child = Instance != nullptr ? FindChildEntity(Instance, FName(TEXT("C"))) : nullptr;
	UTEST_TRUE("I.C saved in its own package", Child != nullptr && Child->IsPackageExternal());
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	const FEntityMetaDataId ChildId = Store.FindEntity(FSoftObjectPath(Child));
	UTEST_TRUE("I.C is in the world store", ChildId.IsSet());
	TestTrue(*FString::Printf(TEXT("I.C alone in its package, saved with entity metadata, reads valid (issues: %s)"), *LexToString(Store.GetEntityIssues(ChildId))), Store.IsEntityUsable(ChildId) && !Store.FindMetadata<FEntityMetaDataSavedRecord>(ChildId));
	Added = FindChildEntity(Instance, AddedName);
	UTEST_NOT_NULL("I.D found after the save", Added);
	const FEntityMetaDataId AddedId = Store.FindEntity(FSoftObjectPath(Added));
	const FEntityMetaDataSavedRecord* AddedRecord = AddedId.IsSet() ? Store.FindMetadata<FEntityMetaDataSavedRecord>(AddedId) : nullptr;
	TestTrue(TEXT("Saved with entity metadata: I.D's record says the map added it"), AddedRecord != nullptr && AddedRecord->bCreatedAtThisLevel);
	CheckAddedChild(*this, TEXT("Saved with entity metadata: I.D"), Store, ClassMetaData, FSoftObjectPath(Instance), FSoftObjectPath(Added), AddedName, /*bInUnknown*/ false);
	return true;
}

/**
 * A child the map adds under an instance, whose own record the scan cannot use (its payload damaged in the map's file), is kept, not dropped
 * as if loading did not create it: prefab P (with a child C) saved; a map holding an instance I of P with a child D the map adds (P's template
 * has no D), saved with entity metadata. Read from the map's file, D reads valid (its record says the map added it). Then the bytes of D's
 * record are overwritten in the map's file and the map is read again: D is MetaDataUnreadable with no record kept (whether the map added it
 * is unknown), not TemplateChildMissing, and reads Unavailable with BaseUnavailable, still listed among I's children. I's list of children
 * then reads Stale, not Valid: it holds a child loading may not create. Before the damage the list reads Valid.
 * The test guards that an unreadable record of the child does not count as a record saying the child was inherited.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCommitOnSaveAddedChildRecordUnreadableTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.CommitOnSave.AddedChildRecordUnreadable", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataCommitOnSaveAddedChildRecordUnreadableTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::CommitOnSave;
	using UE::EntityMetaData::Tests::GymLookup::FindChildEntity;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	// The test damages one of its own records on purpose, so the test folder's packages are not checked the way PackageTables checks them
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("AddedChildUnreadable"), /*bCheckPackageTables*/ false);
	const FString Folder = TestContent.GetPackagePath();
	UEntityPrefab* P = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Damaged_P"), Folder / TEXT("Damaged_P"));
	UTEST_NOT_NULL("P created", P);
	UE::SceneGraphAPI::CreateEntity(Cast<verse::entity>(P->GeneratedClass->GetDefaultObject()), verse::entity::StaticClass(), FName(TEXT("C")));
	UTEST_TRUE("P saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*P));

	const FString MapPath = Folder / TEXT("Damaged_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(P->GeneratedClass)).SetEntityName(TEXT("Damaged_I")));
	UTEST_NOT_NULL("I placed", Instance);
	const FName AddedName(TEXT("Damaged_D"));
	// Never null (TNotNull): found again by name below
	UE::SceneGraphAPI::CreateEntity(Instance, verse::entity::StaticClass(), AddedName);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	Instance = FindChildEntity(RootOfLevel(World), FName(TEXT("Damaged_I")));
	UTEST_NOT_NULL("I found after the save", Instance);
	const verse::entity* Added = FindChildEntity(Instance, AddedName);
	UTEST_NOT_NULL("I.D found after the save", Added);
	const FSoftObjectPath InstancePath(Instance);
	const FSoftObjectPath AddedPath(Added);
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	// Checks the status of I's list of children as the store reads it
	const auto CheckChildrenListStatus = [this, ClassMetaData, &InstancePath](const TCHAR* InLabel, const UE::EntityMetaData::FEntityMetaDataStore& InStore, UE::EntityMetaData::Read::EReadStatus InExpected)
	{
		const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(InStore, ClassMetaData);
		TArray<UE::EntityMetaData::Read::FResolvedEntityId> Children;
		const UE::EntityMetaData::Read::FReadResult Read = UE::EntityMetaData::Read::ReadResolvedChildren(*Tree, Tree->FindByStoreEntity(InStore.FindEntity(InstancePath)), Children);
		TestEqual(*FString::Printf(TEXT("%s: I's list of children reads %s (%d children)"), InLabel, UE::EntityMetaData::Read::LexToString(InExpected), Children.Num()), FString(UE::EntityMetaData::Read::LexToString(Read.Status)), FString(UE::EntityMetaData::Read::LexToString(InExpected)));
	};

	{
		UE::EntityMetaData::FEntityMetaDataStore Store;
		UE::EntityMetaData::Tests::Utils::ScanAndComposeMap(MapPath, ClassMetaData, Store);
		const UE::EntityMetaData::FEntityMetaDataId AddedId = Store.FindEntity(AddedPath);
		const FEntityMetaDataSavedRecord* AddedRecord = AddedId.IsSet() ? Store.FindMetadata<FEntityMetaDataSavedRecord>(AddedId) : nullptr;
		TestTrue(TEXT("Before: I.D's record says the map added it"), AddedRecord != nullptr && AddedRecord->bCreatedAtThisLevel);
		CheckAddedChild(*this, TEXT("Before: I.D"), Store, ClassMetaData, InstancePath, AddedPath, AddedName, /*bInUnknown*/ false);
		CheckChildrenListStatus(TEXT("Before"), Store, UE::EntityMetaData::Read::EReadStatus::Valid);
	}

	UTEST_TRUE("I.D's record damaged in the map's file", UE::EntityMetaData::Tests::Utils::DamagePayloadIn(FName(*MapPath), AddedPath, *FEntityMetaDataSavedRecord::StaticStruct()));
	AddExpectedMessage(TEXT("structured metadata payload"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 0);
	UE::EntityMetaData::FEntityMetaDataStore Store;
	UE::EntityMetaData::Tests::Utils::ScanAndComposeMap(MapPath, ClassMetaData, Store);
	const UE::EntityMetaData::FEntityMetaDataId AddedId = Store.FindEntity(AddedPath);
	UTEST_TRUE("After: I.D is in the store", AddedId.IsSet());
	// The scenario: the scan could not use I.D's record and kept none
	TestTrue(*FString::Printf(TEXT("After: I.D is MetaDataUnreadable (issues: %s)"), *LexToString(Store.GetEntityIssues(AddedId))), EnumHasAnyFlags(Store.GetEntityIssues(AddedId), EIssue::MetaDataUnreadable));
	TestNull(TEXT("After: I.D's half-read record is not kept"), Store.FindMetadata<FEntityMetaDataSavedRecord>(AddedId));
	CheckAddedChild(*this, TEXT("After: I.D"), Store, ClassMetaData, InstancePath, AddedPath, AddedName, /*bInUnknown*/ true);
	CheckChildrenListStatus(TEXT("After"), Store, UE::EntityMetaData::Read::EReadStatus::Stale);
	return true;
}

/**
 * A save whose package cannot be read again keeps the records read before, flagged MetaDataUnreadable, and no decision is taken from those
 * stale records about whether loading creates the entities: they read Unavailable and keep their place. Content: a prefab Stale_P whose
 * template has a child Stale_Cab (a mesh), and Stale_Instance, an instance of Stale_P in a map, which overrides Stale_Cab's mesh sort (so
 * the instance's package saves Stale_Cab). Stale_P then deletes Stale_Cab and is saved: the map's Stale_Cab is a leftover loading does not
 * create (TemplateChildMissing, the canary of the setup). Then the instance's package is told saved with a file that cannot be read: the
 * store keeps the old records, so whether the file the save wrote still holds Stale_Cab is unknown. Stale_Cab reads Unavailable and is
 * listed, instead of NotPresent from the stale facts.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCommitOnSaveUnreadableResaveTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.CommitOnSave.UnreadableResaveKeepsPlace", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataCommitOnSaveUnreadableResaveTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::CommitOnSave;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("CommitOnSaveUnreadableResave"));
	const FString Folder = TestContent.GetPackagePath();
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("Stale_P"), Folder / TEXT("Stale_P"));
	UTEST_NOT_NULL("Stale_P created", Prefab);
	verse::entity* Template = Prefab != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	UTEST_NOT_NULL("Stale_P's template", Template);
	verse::entity* TemplateCab = UE::SceneGraphAPI::CreateEntity(Template, verse::entity::StaticClass(), FName(TEXT("Stale_Cab")));
	UTEST_NOT_NULL("Stale_P's Stale_Cab", TemplateCab);
	verse::mesh_component* TemplateMesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(TemplateCab, verse::mesh_component::StaticClass()));
	UTEST_NOT_NULL("Stale_P's Stale_Cab with a mesh", TemplateMesh);
	SetInt64("TranslucencySortPriority", 2, *TemplateMesh);
	const FName CabName = TemplateCab->GetFName();
	UTEST_TRUE("Stale_P saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));

	const FString MapPath = Folder / TEXT("Stale_Map");
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(TEXT("Stale_Instance")));
	UTEST_NOT_NULL("Stale_Instance placed", Instance);
	verse::entity* Cab = nullptr;
	for (TNonNullPtr<verse::entity> Child : Instance->GetEntities())
	{
		Cab = Child->GetFName() == CabName ? Child.Get() : Cab;
	}
	verse::mesh_component* CabMesh = Cab != nullptr ? FindComponent<verse::mesh_component>(*Cab) : nullptr;
	UTEST_NOT_NULL("Stale_Instance's Stale_Cab has the template's mesh", CabMesh);
	SetInt64("TranslucencySortPriority", 5, *CabMesh);
	const FSoftObjectPath CabPath(Cab);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	UTEST_TRUE("Its packages saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
	World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata", WorldMetaData);
	WorldMetaData->FlushPendingPackageChanges();
	WorldMetaData->Refresh();
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	UTEST_TRUE("The store holds Stale_Cab", Store.IsValid(Store.FindEntity(CabPath)));

	// Stale_P deletes Stale_Cab: the map's Stale_Cab is a leftover loading does not create. The template is the class default object of the
	// class the last compile made
	verse::entity* CompiledTemplate = Prefab->GeneratedClass->GetDefaultObject<verse::entity>();
	verse::entity* CompiledCab = nullptr;
	for (TNonNullPtr<verse::entity> Child : CompiledTemplate->GetEntities())
	{
		CompiledCab = Child->GetFName() == CabName ? Child.Get() : CompiledCab;
	}
	UTEST_NOT_NULL("Stale_P's compiled template holds Stale_Cab", CompiledCab);
	UTEST_TRUE("Stale_P deletes Stale_Cab", UE::SceneGraphAPI::RemoveOwnedEntity(CompiledTemplate, CompiledCab));
	UTEST_TRUE("Stale_P saved without Stale_Cab", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	const FEntityMetaDataId CabId = Store.FindEntity(CabPath);
	UTEST_TRUE("Canary: the map's Stale_Cab is a leftover (TemplateChildMissing)", Store.IsValid(CabId) && EnumHasAnyFlags(Store.GetEntityIssues(CabId), EIssue::TemplateChildMissing));

	// The instance's package told saved, with a file that cannot be read
	AddExpectedMessage(TEXT("could not be read from"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ 1);
	// The read of the file that does not exist also logs that it could not be opened as a package, once
	AddExpectedMessagePlain(TEXT("EntityMetaDataNoSuchFile.uasset' as a package"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	const FName InstancePackage = Store.GetPackageName(CabId);
	WorldMetaData->UpdateStoreFromSavedPackage(InstancePackage, FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("EntityMetaDataNoSuchFile.uasset")));
	const FEntityMetaDataId StaleCabId = Store.FindEntity(CabPath);
	UTEST_TRUE("After the unreadable read: Stale_Cab keeps its record", Store.IsValid(StaleCabId));
	const EIssue Issues = Store.GetEntityIssues(StaleCabId);
	TestTrue(*FString::Printf(TEXT("After the unreadable read: Stale_Cab is MetaDataUnreadable (issues %s)"), *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::MetaDataUnreadable));
	TestFalse(*FString::Printf(TEXT("After the unreadable read: nothing is decided from its stale record (issues %s)"), *LexToString(Issues)), EnumHasAnyFlags(Issues, EIssue::TemplateChildMissing | EIssue::ClassMissing));
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const Read::FResolvedEntityId Node = Tree->FindByStoreEntity(StaleCabId);
	TestTrue(TEXT("After the unreadable read: Stale_Cab keeps its place"), Node.IsSet());
	const Read::FReadResult Result = Read::Private::GetEntityReadResult(Compose::Private::MakeInheritanceChain(Store, StaleCabId, ClassMetaData), ClassMetaData);
	TestEqual(TEXT("After the unreadable read: Stale_Cab reads Unavailable"), FString(LexToString(Result.Status)), FString(LexToString(Read::EReadStatus::Unavailable)));
	return true;
}

/**
 * A package saved under two cached prefabs' folders invalidates both: a prefab S26_Outer, and a prefab S26_Inner saved inside S26_Outer's
 * folder (S26_Outer/S26_Inner, where S26_Outer's template entity of that name would keep its owned entities), both read by the class
 * metadata. Then a package is saved under S26_Inner's folder (S26_Outer/S26_Inner/S26_Leaf): the package may be a removal placeholder or a
 * template entity of either prefab, so both are dropped (OnClassesInvalidated lists both classes), not only the nearer S26_Inner.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCommitOnSaveNestedPrefabFolderTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.CommitOnSave.PackageUnderTwoPrefabFoldersInvalidatesBoth", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataCommitOnSaveNestedPrefabFolderTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("CommitOnSaveNestedFolder"));
	const FString OuterPackage = TestContent.GetPackagePath() / TEXT("S26_Outer");
	const FString InnerPackage = OuterPackage / TEXT("S26_Inner");
	UEntityPrefab* Outer = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("S26_Outer"), OuterPackage);
	UEntityPrefab* Inner = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("S26_Inner"), InnerPackage);
	UTEST_NOT_NULL("S26_Outer created", Outer);
	UTEST_NOT_NULL("Both prefabs created", Inner);
	UTEST_TRUE("S26_Outer saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Outer));
	UTEST_TRUE("S26_Inner saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Inner));
	const FTopLevelAssetPath OuterClass(Outer->GeneratedClass);
	const FTopLevelAssetPath InnerClass(Inner->GeneratedClass);
	UTEST_TRUE("Both prefabs are read by the class metadata", ClassMetaData->FindOrLoad(OuterClass) != nullptr && ClassMetaData->FindOrLoad(InnerClass) != nullptr);

	TSet<FTopLevelAssetPath> Dropped;
	const FDelegateHandle Handle = ClassMetaData->OnClassesInvalidated().AddLambda([&Dropped](TConstArrayView<FTopLevelAssetPath> ClassPaths)
	{
		Dropped.Append(ClassPaths);
	});
	ON_SCOPE_EXIT
	{
		ClassMetaData->OnClassesInvalidated().Remove(Handle);
	};
	UEntityPrefab* Leaf = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("S26_Leaf"), InnerPackage / TEXT("S26_Leaf"));
	UTEST_NOT_NULL("S26_Leaf created", Leaf);
	UTEST_TRUE("S26_Leaf saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Leaf));
	UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
	AddInfo(FString::Printf(TEXT("%d classes dropped by the save under both folders."), Dropped.Num()));
	TestTrue(TEXT("The nearer prefab, S26_Inner, is dropped"), Dropped.Contains(InnerClass));
	TestTrue(TEXT("The farther prefab, S26_Outer, is dropped too"), Dropped.Contains(OuterClass));
	return true;
}

namespace UE::EntityMetaData::Tests::ExternalizeToggle
{

using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

static verse::entity* PrefabRootOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr ? Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

static verse::entity* FindChildByBase(const verse::entity& InEntity, FName InBase)
{
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		if (BaseNameOf(Child->GetFName()) == InBase)
		{
			return Child.Get();
		}
	}
	return nullptr;
}

static verse::entity* FindLevelChild(UWorld* InWorld, FName InBase)
{
	if (InWorld == nullptr)
	{
		return nullptr;
	}
	ALevelEntity* LevelActor = ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel);
	return LevelActor != nullptr ? FindChildByBase(*LevelActor->GetLevelEntity(), InBase) : nullptr;
}

/**
 * Compiles and saves a prefab with the packages of its children saved in their own packages, then the prefab's other dirty packages
 * (removal placeholders; never a package of another prefab or map) in a second save whose failure is only logged. Not the shared
 * Utils::SavePrefab: a prefab toggled back to saving its children inline keeps the removal placeholder of a removed child with its emptied
 * package, whose save fails, and the shared helper saves every external package of the prefab's objects. The class metadata's package
 * watcher drops the prefab's cached classes at the end of the saves.
 */
static bool SavePrefab(UEntityPrefab& InOutPrefab)
{
	FKismetEditorUtilities::CompileBlueprint(&InOutPrefab, EBlueprintCompileOptions::SkipSave);
	TArray<UPackage*> Packages = { InOutPrefab.GetPackage() };
	TFunction<void(const verse::entity&)> Collect = [&Packages, &InOutPrefab, &Collect](const verse::entity& Entity)
	{
		for (TNonNullPtr<verse::entity> Child : Entity.GetEntities())
		{
			if (Child->GetPackage() != InOutPrefab.GetPackage())
			{
				Packages.AddUnique(Child->GetPackage());
			}
			Collect(*Child);
		}
	};
	Collect(*PrefabRootOf(&InOutPrefab));
	bool bSaved = UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ false);
	const bool bOthersSaved = UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ InOutPrefab.GetPackage()->GetName() }, /*bSaveMapPackages*/ false);
	UE_CLOGF(!bOthersSaved, LogTemp, Display, "[ExternalizeToggle] a dirty content package failed to save after '%ls'", *InOutPrefab.GetName());
	return bSaved;
}

static FString ChildBases(const verse::entity& InEntity)
{
	TArray<FString> Names;
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		Names.Add(BaseNameOf(Child->GetFName()).ToString());
	}
	Names.Sort();
	return FString::Join(Names, TEXT(", "));
}

} // namespace UE::EntityMetaData::Tests::ExternalizeToggle

/**
 * Children externalization toggled on an entity that already removed its template child, at instance and at prefab level. The prefab P0
 * derives the truck prefab the test makes (MakeTruckPrefab).
 * - A, an instance of P0, removes the template child with its children inline, saves, externalizes them, saves;
 * - B, an instance of P0, externalizes first, removes the template child (a removal placeholder package), saves, turns externalization
 *   off, saves;
 * - E, an instance of P0, does as B, then externalizes again and saves;
 * - the prefabs P2, P3, P4 derive P0 and do the same at prefab level (as A, B, E); C, D, F are instances of P2, P3, P4.
 * Then P0 adds a grandchild under its template child and only P0 is saved. Loading keeps every removal through the toggles (the stale
 * placeholder an entity leaves when it turns externalization off is ignored, KEB_RemovalPlaceholderCountsOnlyWhenExternal); the map's
 * metadata, read without loading the map, must list the same children, and the records of A, B and E must hold an external-children flag
 * equal to the layout each instance ended in. Needs one file per entity for instances and prefabs, which the saving test settings turn on.
 *
 * Depends on entity::InjectDynamicImportsFor (Entity.cpp) importing the external overrides: without them, reloading the map in the session
 * that emptied a removed child's package crashes in FExternalObjectsOverrideHelper::LoadExternalObjects (the package is found in memory
 * without a linker, and the linker is dereferenced); with them, the external objects are found first and the test passes.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataExternalizeToggleTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ExternalizeAfterRemoval", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataExternalizeToggleTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ExternalizeToggle;
	using namespace UE::EntityMetaData;

	// Leaves no map open: the world's metadata would otherwise compose again on every later invalidation of the generated structs
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ExternalizeToggle"));
	const FString Folder = TestContent.GetPackagePath();
	const UEntityPrefab* BasePrefab = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, Folder);
	if (BasePrefab == nullptr)
	{
		return true;
	}
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const verse::entity* BaseRoot = PrefabRootOf(BasePrefab);
	UTEST_TRUE("Template has a child", BaseRoot->GetEntities().Num() > 0);
	const FName TemplateChild = BaseNameOf(BaseRoot->GetEntities()[0]->GetFName());

	// Part of prefab names, which must be Verse identifiers: the short form's "-" is not allowed
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8).Replace(TEXT("-"), TEXT("_"));

	// Removes the template child of an entity, externalizing its children before (bExternalFirst) or after the removal, and back again
	// (bToggleBack); the entity is found again after each save (compiling a prefab replaces its default object). The package the removed
	// child was saved in while externalized first, by label
	TMap<FString, FString> RemovedChildPackages;
	auto RemoveAndToggle = [&](TFunctionRef<verse::entity*()> GetEntity, bool bExternalFirst, bool bToggleBack, TFunctionRef<void()> Save, const FString& Label)
	{
		if (bExternalFirst)
		{
			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(GetEntity(), true);
			Save();
		}
		verse::entity* Child = FindChildByBase(*GetEntity(), TemplateChild);
		if (TestNotNull(*(Label + TEXT(" has the template child")), Child))
		{
			if (bExternalFirst)
			{
				RemovedChildPackages.Add(Label, Child->GetPackage()->GetName());
			}
			TestTrue(*(Label + TEXT(" removes the template child")), UE::SceneGraphAPI::RemoveOwnedEntity(GetEntity(), Child));
		}
		Save();
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(GetEntity(), !bExternalFirst);
		Save();
		if (bToggleBack)
		{
			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(GetEntity(), bExternalFirst);
			Save();
		}
		UE_LOGF(LogTemp, Display, "[ExternalizeToggle] %ls: ends external %d, children %ls", *Label, GetEntity()->GetSaveOwnedEntitiesAsExternalFiles(), *ChildBases(*GetEntity()));
	};

	UEntityPrefab* P0 = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(BasePrefab->GeneratedClass), *FString::Printf(TEXT("EMT_P0_%s"), *RunId), Folder / FString::Printf(TEXT("EMT_P0_%s"), *RunId));
	UTEST_NOT_NULL("P0 created", P0);
	UTEST_TRUE("P0 saved", SavePrefab(*P0));
	const TCHAR* Kinds[] = { TEXT("inline, then externalized"), TEXT("externalized, then inline"), TEXT("externalized, inline, externalized") };
	UEntityPrefab* Derived[3] = {};
	for (int32 Index = 0; Index < 3; ++Index)
	{
		const FString Name = FString::Printf(TEXT("EMT_P%d_%s"), Index + 2, *RunId);
		UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(P0->GeneratedClass), *Name, Folder / Name);
		UTEST_NOT_NULL(*FString::Printf(TEXT("P%d created"), Index + 2), Prefab);
		Derived[Index] = Prefab;
		auto Save = [this, Prefab]()
		{
			TestTrue(TEXT("Prefab saved"), SavePrefab(*Prefab));
		};
		RemoveAndToggle([Prefab]() { return PrefabRootOf(Prefab); }, /*bExternalFirst*/ Index >= 1, /*bToggleBack*/ Index == 2, Save, FString::Printf(TEXT("P%d (%s)"), Index + 2, Kinds[Index]));
	}

	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	const FString MapPath = Folder / FString::Printf(TEXT("EMT_Map_%s"), *RunId);
	UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	// A, B, E edit at instance level (instances of P0); C, D, F are instances of P2, P3, P4
	const UEntityPrefab* InstancePrefabs[] = { P0, P0, P0, Derived[0], Derived[1], Derived[2] };
	const TCHAR* Labels[] = { TEXT("A"), TEXT("B"), TEXT("E"), TEXT("C"), TEXT("D"), TEXT("F") };
	TArray<FName> Names;
	for (int32 Index = 0; Index < UE_ARRAY_COUNT(Labels); ++Index)
	{
		const FName Name(*FString::Printf(TEXT("EMT_%s"), Labels[Index]));
		verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(InstancePrefabs[Index]->GeneratedClass)).SetEntityName(Name));
		UTEST_NOT_NULL(*FString::Printf(TEXT("Instance %s placed"), Labels[Index]), Instance);
		Names.Add(Name);
	}
	UTEST_TRUE("Map saved (instances)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
	auto SaveMap = [this, &Folder]()
	{
		TestTrue(TEXT("Map saved"), UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
	};
	for (int32 Index = 0; Index < 3; ++Index)
	{
		const FName Name = Names[Index];
		RemoveAndToggle([Name]() { return FindLevelChild(GEditor->GetEditorWorldContext().World(), Name); }, /*bExternalFirst*/ Index >= 1, /*bToggleBack*/ Index == 2, SaveMap, FString::Printf(TEXT("Instance %s (%s)"), Labels[Index], Kinds[Index]));
	}

	// The world metadata, which applied every save as it ended (the toggles included: the packages already in an owner's folder are read
	// when the owner starts saving its owned entities in their own packages), holds what a fresh scan of the saved map gives
	if (UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(GEditor->GetEditorWorldContext().World()); TestNotNull(TEXT("World metadata of the open map"), WorldMetaData))
	{
		WorldMetaData->FlushPendingPackageChanges();
		FEntityMetaDataStore Fresh;
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		ScanPackageMetaData(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), FName(*MapPath), Options, Fresh);
		Compose::ComposeDirtyEntities(ClassMetaData, Fresh);
		TMap<FString, FString> Kept;
		TMap<FString, FString> Scanned;
		Tests::DescribeComposedStore(WorldMetaData->GetStore(), ClassMetaData, Kept);
		Tests::DescribeComposedStore(Fresh, ClassMetaData, Scanned);
		TArray<FString> Diffs;
		Tests::DiffComposedStoreDescriptions(Kept, Scanned, Diffs);
		for (int32 Index = 0; Index < FMath::Min(Diffs.Num(), 20); ++Index)
		{
			AddError(FString::Printf(TEXT("After the instance toggles: the world store differs from a fresh scan: %s"), *Diffs[Index]));
		}
		TestTrue(*FString::Printf(TEXT("After the instance toggles: the world store equals a fresh scan (%d lines)"), Kept.Num()), Diffs.IsEmpty());

		// The raw store too, which the composed description cannot see entirely: B, now saving its owned entities in the map, left the
		// removed child's package and its removal placeholder (the same name with "_removed") on disk; neither counts any more
		// (KEB_RemovalPlaceholderCountsOnlyWhenExternal), so the store no longer holds them
		const FString* ChildPackage = RemovedChildPackages.Find(FString::Printf(TEXT("Instance %s (%s)"), Labels[1], Kinds[1]));
		if (TestNotNull(TEXT("Instance B's removed child was saved in its own package"), ChildPackage))
		{
			const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
			TestFalse(*FString::Printf(TEXT("The world store no longer holds B's removed child package '%s'"), **ChildPackage), Store.HasPackage(FName(**ChildPackage)));
			const FString Placeholder = *ChildPackage + TEXT("_removed");
			TestFalse(*FString::Printf(TEXT("The world store no longer holds B's removal placeholder package '%s'"), *Placeholder), Store.HasRemovedEntities(FName(*Placeholder)));
		}
	}

	// P0 adds a grandchild under its template child; only P0 is saved
	if (verse::entity* Template = FindChildByBase(*PrefabRootOf(P0), TemplateChild))
	{
		UE::SceneGraphAPI::CreateEntity(Template, verse::entity::StaticClass(), FName(TEXT("LateGrandChild")));
	}
	UTEST_TRUE("P0 re-saved", SavePrefab(*P0));
	for (const UEntityPrefab* Prefab : TArray<const UEntityPrefab*>{ P0, Derived[0], Derived[1], Derived[2] })
	{
		ClassMetaData->InvalidatePackage(Prefab->GetPackage()->GetFName());
	}

	// The map's metadata, read without loading the map
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
	TMap<FName, FString> FromMetaData;
	TMap<FName, bool> RecordExternal;
	{
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		FScanResult ScanResult;
		UTEST_TRUE("The map's metadata was read", ScanPackageMetaData(MapFilename, FName(*MapPath), Options, Store, &ScanResult));
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		// Every removal placeholder read: the archetype path the metadata matches it with is its saved tag
		UE::EntityMetaData::Tests::Utils::CheckRemovalPlaceholderArchetypePaths(*this, Store, ClassMetaData, TEXT("ExternalizeAfterRemoval"));
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
		{
			const FName Base = BaseNameOf(Tree->GetName(Entity));
			if (!Names.Contains(Base))
			{
				return;
			}
			TArray<FString> ChildNames;
			Tree->ForEachChild(Entity, [&Tree, &ChildNames](Read::FResolvedEntityId Child)
			{
				ChildNames.Add(BaseNameOf(Tree->GetName(Child)).ToString());
			});
			ChildNames.Sort();
			FromMetaData.Add(Base, FString::Join(ChildNames, TEXT(", ")));
			if (Tree->HasStoreEntity(Entity))
			{
				RecordExternal.Add(Base, Store.GetRecord(Tree->GetStoreEntityId(Entity)).bHasExternalChildren);
			}
		});
	}

	World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename);
	UTEST_NOT_NULL("Map reloaded", World);
	for (int32 Index = 0; Index < Names.Num(); ++Index)
	{
		const FString Label = FString::Printf(TEXT("Instance %s"), Labels[Index]);
		const verse::entity* Loaded = FindLevelChild(World, Names[Index]);
		if (!TestNotNull(*(Label + TEXT(" reloaded")), Loaded))
		{
			continue;
		}
		const FString LoadedChildren = ChildBases(*Loaded);
		UE_LOGF(LogTemp, Display, "[ExternalizeToggle] loading %ls: external %d, children %ls; metadata children %ls", *Label, Loaded->GetSaveOwnedEntitiesAsExternalFiles(), *LoadedChildren, FromMetaData.Contains(Names[Index]) ? *FromMetaData[Names[Index]] : TEXT("<not listed>"));
		// Pinned: the removal survives every toggle, at instance and at prefab level
		TestNull(*(Label + TEXT(": Loading: the template child stays removed")), FindChildByBase(*Loaded, TemplateChild));
		const FString* MetaData = FromMetaData.Find(Names[Index]);
		if (TestNotNull(*(Label + TEXT(": listed by the metadata")), MetaData))
		{
			TestEqual(*(Label + TEXT(": metadata children agree with loading")), *MetaData, LoadedChildren);
		}
		if (Index < 3)
		{
			// A, B and E edit at instance level: each has a record
			const bool* bExternal = RecordExternal.Find(Names[Index]);
			if (TestNotNull(*(Label + TEXT(": has a record in the metadata")), bExternal))
			{
				TestEqual(*(Label + TEXT(": the record's external-children flag is the layout it ended in")), *bExternal, Loaded->GetSaveOwnedEntitiesAsExternalFiles());
			}
		}
	}
	return true;
}

namespace UE::EntityMetaData::Tests::NullOwnedEntitySave
{

static verse::entity* PrefabRootOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr && InPrefab->GeneratedClass != nullptr ? Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

/**
 * Base names of the valid children of a live entity, sorted, joined by ','. The entity may be one that is never initialized (a prefab's
 * class default object), whose owned entities can hold a null entry: such an entry is skipped, as loading drops it when it initializes an
 * entity of the prefab.
 */
static FString LiveChildren(const verse::entity& InEntity)
{
	TArray<FString> Names;
	FForEachEntityHelper::ForEachEntity(&InEntity, [&Names](const verse::entity* Child)
	{
		if (IsValid(Child))
		{
			Names.Add(UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Child->GetFName()).ToString());
		}
		return true;
	}, EEntityIterationFlags::SkipValidCheck);
	Names.Sort();
	return FString::Join(Names, TEXT(","));
}

/** The number of null entries in the owned entities of a live entity. */
static int32 NumNullChildren(const verse::entity& InEntity)
{
	int32 NumNull = 0;
	FForEachEntityHelper::ForEachEntity(&InEntity, [&NumNull](const verse::entity* Child)
	{
		NumNull += Child == nullptr ? 1 : 0;
		return true;
	}, EEntityIterationFlags::SkipValidCheck);
	return NumNull;
}

/** Base names of the children of the node InEntity of InTree, sorted, joined by ','. */
static FString MetaDataChildren(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InEntity)
{
	TArray<FString> Names;
	InTree.ForEachChild(InEntity, [&InTree, &Names](UE::EntityMetaData::Read::FResolvedEntityId Child)
	{
		Names.Add(UE::EntityMetaData::Tests::GymLookup::BaseNameOf(InTree.GetName(Child)).ToString());
	});
	Names.Sort();
	return FString::Join(Names, TEXT(","));
}

static UEntityPrefab* LoadPrefab(const FString& InPackage)
{
	return LoadObject<UEntityPrefab>(nullptr, *(InPackage + TEXT(".") + FPackageName::GetShortName(InPackage)));
}

} // namespace UE::EntityMetaData::Tests::NullOwnedEntitySave

/**
 * A derived prefab saved with entity metadata while its parent prefab's class default object holds a null owned entity: the save completes,
 * the record lists no removed child for the null entry, and the metadata read from the saved package agrees with loading.
 *
 * The content (single session, in the test's own folder): a prefab NOE_Nested whose root has a child NestedOwnChild; a prefab NOE_Outer whose
 * root holds NestedInstance, an instance of NOE_Nested, and an entity PlainChild; a prefab NOE_Derived derived from NOE_Outer. All three
 * saved, then the session reset (ResetSessionForNextStep) and NOE_Outer and NOE_Derived loaded again.
 *
 * Then, as a user can: NOE_Nested is force-deleted, which nulls the references to it, NestedInstance among them, in NOE_Outer's class default
 * object; NOE_Outer is autosaved (SAVE_FromAutosave, into the project's Saved/Autosaves folder): an autosave does not compile the prefab, so
 * its class default object, never initialized, keeps the null entry; then NOE_Derived is saved (SavePrefab), with NOE_Outer's class default
 * object as the archetype of its own.
 *
 * The deletion also removes the files of NOE_Outer and NOE_Derived, which both hold an instance of NOE_Nested: NOE_Derived's save writes its
 * file again, and NOE_Outer is saved after it (SavePrefab, which compiles it), as a user saves what the deletion left dirty.
 *
 * Checked after a second session reset, from the saved package without loading: NOE_Derived's root record lists no removed child named after
 * NestedInstance, and the root's children in NOE_Derived's class metadata are those loading gives NOE_Derived's class default object
 * (PlainChild).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataNullOwnedEntitySaveTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.NullOwnedEntitySave", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataNullOwnedEntitySaveTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// In an editor with a renderer, the force-delete of NOE_Nested below crashes the editor: replacing the references to NOE_Nested dirties
	// the thumbnail of NOE_Outer, and the entity prefab thumbnail renderer (UEntityPrefabThumbnailRenderer::CanVisualizeAsset) walks the
	// entities of NOE_Outer's class default object and asserts on the null owned entity the deletion leaves. The same steps pass without a
	// renderer, where the test runs
	// @todo_sg_metadata run with a renderer too once the entity prefab thumbnail renderer skips null owned entities
	if (FApp::CanEverRender())
	{
		AddInfo(TEXT("Skipped in an editor with a renderer: force-deleting NOE_Nested crashes the editor in UEntityPrefabThumbnailRenderer::CanVisualizeAsset, on the null owned entity the deletion leaves. Run it with -nullrhi."));
		return true;
	}
	// The asset registry reports a file event for NOE_Nested's package file (written by its save) after the force-delete marked the package
	// deleted in the editor (its last asset deleted, FAssetRegistryModule::AssetDeleted); the directory watcher decides when it reports it, so
	// any number
	AddExpectedMessagePlain(TEXT("package was marked as deleted in editor, but has been modified on disk"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::NullOwnedEntitySave;
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::Utils::SavePrefab;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("NullOwnedEntitySave"));
	const FString Folder = TestContent.GetPackagePath();
	const FString NestedPackage = Folder / TEXT("NOE_Nested");
	const FString OuterPackage = Folder / TEXT("NOE_Outer");
	const FString DerivedPackage = Folder / TEXT("NOE_Derived");
	const FString AutosaveFolder = FPaths::ConvertRelativePathToFull(FPaths::ProjectSavedDir() / TEXT("Autosaves") / TEXT("EntityMetaDataTests") / FPaths::GetCleanFilename(Folder));
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*AutosaveFolder, /*RequireExists*/ false, /*Tree*/ true);
	};
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec ResetSpec = { { Folder }, { TEXT("NOE_") }, { Folder } };
	const TSubclassOf<verse::entity> EntityClass(verse::entity::StaticClass());

	// The prefabs
	UEntityPrefab* Nested = UE::SceneGraphUtil::CreatePrefabOfType(EntityClass, TEXT("NOE_Nested"), NestedPackage);
	UTEST_NOT_NULL("NOE_Nested created", Nested);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(Nested), EntityClass, FName(TEXT("NestedOwnChild")));
	UTEST_TRUE("NOE_Nested saved", SavePrefab(*Nested));
	UEntityPrefab* Outer = UE::SceneGraphUtil::CreatePrefabOfType(EntityClass, TEXT("NOE_Outer"), OuterPackage);
	UTEST_NOT_NULL("NOE_Outer created", Outer);
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(Outer), Nested->GeneratedClass.Get(), FName(TEXT("NestedInstance")));
	UE::SceneGraphAPI::CreateEntity(PrefabRootOf(Outer), EntityClass, FName(TEXT("PlainChild")));
	UTEST_TRUE("NOE_Outer saved", SavePrefab(*Outer));
	UEntityPrefab* Derived = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Outer->GeneratedClass.Get()), TEXT("NOE_Derived"), DerivedPackage);
	UTEST_NOT_NULL("NOE_Derived created", Derived);
	UTEST_TRUE("NOE_Derived saved", SavePrefab(*Derived));
	const FTopLevelAssetPath DerivedClassPath(Derived->GeneratedClass.Get());

	// The prefabs loaded again, as a new editor session loads them
	UTEST_TRUE("Session reset after authoring", UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, ResetSpec, TEXT("NullOwnedEntitySave after authoring")));
	Outer = LoadPrefab(OuterPackage);
	Derived = LoadPrefab(DerivedPackage);
	Nested = LoadPrefab(NestedPackage);
	UTEST_NOT_NULL("NOE_Outer loaded", Outer);
	UTEST_NOT_NULL("NOE_Derived loaded", Derived);
	UTEST_NOT_NULL("The prefabs loaded", Nested);
	// Held as an editor holds the prefabs it has open: the deletion collects garbage, which would otherwise unload them
	TStrongObjectPtr<UEntityPrefab> HeldOuter(Outer);
	TStrongObjectPtr<UEntityPrefab> HeldDerived(Derived);

	// NOE_Nested force-deleted: NOE_Outer's class default object keeps a null entry in place of NestedInstance
	TArray<UObject*> ToDelete = { Nested };
	UTEST_EQUAL("NOE_Nested force-deleted", ObjectTools::ForceDeleteObjects(ToDelete, /*bShowConfirmation*/ false), 1);
	Nested = nullptr;
	UTEST_FALSE("NOE_Nested's file is gone", FPackageName::DoesPackageExist(NestedPackage));
	const verse::entity* OuterRoot = PrefabRootOf(Outer);
	UTEST_NOT_NULL("NOE_Outer's class default object", OuterRoot);
	AddInfo(FString::Printf(TEXT("After the deletion: NOE_Outer's root children [%s], %d null entries."), *LiveChildren(*OuterRoot), NumNullChildren(*OuterRoot)));
	UTEST_EQUAL("The scenario holds: NOE_Outer's class default object holds a null owned entity", NumNullChildren(*OuterRoot), 1);

	// NOE_Outer autosaved, which does not compile it (its class default object keeps the null entry), then NOE_Derived saved
	const FString AutosaveFilename = AutosaveFolder / (TEXT("NOE_Outer") + FPackageName::GetAssetPackageExtension());
	UTEST_TRUE("NOE_Outer autosaved", GEditor->Exec(nullptr, *FString::Printf(TEXT("OBJ SAVEPACKAGE PACKAGE=\"%s\" FILE=\"%s\" SILENT=true AUTOSAVING=true"), *Outer->GetPackage()->GetName(), *AutosaveFilename)));
	Outer->GetPackage()->MarkPackageDirty();
	UTEST_EQUAL("The scenario holds: after the autosave NOE_Outer's class default object still holds the null owned entity", NumNullChildren(*PrefabRootOf(Outer)), 1);
	UTEST_TRUE("NOE_Derived saved with entity metadata", SavePrefab(*Derived));
	// The deletion also removed NOE_Outer's file (NOE_Outer held an instance of NOE_Nested): NOE_Outer saved, as a user saves the prefabs the
	// deletion left dirty, so that NOE_Derived can load. Its save compiles it, which leaves the null entry out
	UTEST_TRUE("NOE_Outer saved", SavePrefab(*Outer));

	// Read from the saved package without loading it, after a new session start, then loaded
	HeldOuter.Reset();
	HeldDerived.Reset();
	UTEST_TRUE("Session reset after the saves", UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, ResetSpec, TEXT("NullOwnedEntitySave after the saves")));
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const FEntityClassMetaData* DerivedMetaData = ClassMetaData->FindOrLoad(DerivedClassPath);
	UTEST_NOT_NULL("NOE_Derived's class metadata", DerivedMetaData);
	const FEntityMetaDataId RootRecord = UE::EntityMetaData::Tests::Utils::FindFirstRoot(DerivedMetaData->Templates);
	UTEST_TRUE("NOE_Derived's root has a record", RootRecord.IsSet() && DerivedMetaData->Templates.HasSavedRecord(RootRecord));
	const TArray<FName>* Removed = DerivedMetaData->Templates.FindOwnRemovedEntities(RootRecord);
	const bool bListsNestedInstance = Removed != nullptr && Removed->ContainsByPredicate([](FName Name) { return UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Name) == FName(TEXT("NestedInstance")); });
	AddInfo(FString::Printf(TEXT("NOE_Derived's root record removes [%s]."), Removed != nullptr ? *FString::JoinBy(*Removed, TEXT(","), [](FName Name) { return Name.ToString(); }) : TEXT("")));
	TestFalse(TEXT("NOE_Derived's root record lists no removed child for the null entry"), bListsNestedInstance);
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(DerivedMetaData->Templates, ClassMetaData);
	const FString FromMetaData = MetaDataChildren(*Tree, Tree->FindByStoreEntity(RootRecord));

	Derived = LoadPrefab(DerivedPackage);
	UTEST_NOT_NULL("NOE_Derived loaded", Derived);
	const verse::entity* DerivedRoot = PrefabRootOf(Derived);
	UTEST_NOT_NULL("NOE_Derived's class default object", DerivedRoot);
	const FString FromLoading = LiveChildren(*DerivedRoot);
	AddInfo(FString::Printf(TEXT("NOE_Derived's root children: loading [%s], metadata [%s]."), *FromLoading, *FromMetaData));
	TestEqual(TEXT("NOE_Derived's root children: loading keeps PlainChild alone (pinned)"), FromLoading, FString(TEXT("PlainChild")));
	TestEqual(TEXT("NOE_Derived's root children: the metadata agrees with loading"), FromMetaData, FromLoading);
	return true;
}

/*
 * Which of a prefab's template components the record of an instance takes as inherited, now that the save in progress answers it for the
 * objects of another package (RecordLoadingRules::IsSaved: SavePackage's saveable test on the object in memory). The test saves the
 * prefabs of each of its sub-checks and one map of their instances, then compares, per instance, the components the map's metadata composes
 * (read from the files, the prefabs' files included) with the components loading gives; in the session and once the session is reset
 * (nothing of the test in memory, the prefabs loaded again from their files), as noted per sub-check. Components are compared by name and
 * class.
 */
namespace UE::EntityMetaData::Tests::SaveableTemplate
{

using UE::EntityMetaData::Tests::Utils::FindComponentNamed;

/** The run's content folder (FScopedTestContentFolder), set by the test for its duration. */
static FString GFolder;

static FString PrefabPackage(const TCHAR* InKey)
{
	return GFolder / FString::Printf(TEXT("ST_Prefab_%s"), InKey);
}

static FString MapPackage()
{
	return GFolder / TEXT("ST_Map");
}

static FString MapFilename()
{
	return FPackageName::LongPackageNameToFilename(MapPackage(), FPackageName::GetMapPackageExtension());
}

static verse::entity* PrefabRootOf(const UEntityPrefab* InPrefab)
{
	return InPrefab != nullptr && InPrefab->GeneratedClass != nullptr ? Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject()) : nullptr;
}

static UEntityPrefab* LoadPrefab(const TCHAR* InKey)
{
	const FString Package = PrefabPackage(InKey);
	return LoadObject<UEntityPrefab>(nullptr, *(Package + TEXT(".") + FPackageName::GetShortName(Package)));
}

static UEntityPrefab* MakePrefab(const TCHAR* InKey)
{
	return UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), FPackageName::GetShortName(PrefabPackage(InKey)), PrefabPackage(InKey));
}

static UClass* PayloadClass()
{
	return UE::EntityMetaData::Tests::Utils::FindComponentTestSuiteClass(TEXT("entity_metadata_test_payload_component"));
}

static void SetPayloadMode(int64 InMode, verse::component& InOutComponent)
{
	if (const FNumericProperty* Numeric = CastField<FNumericProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(InOutComponent.GetClass(), TEXT("PayloadMode"))))
	{
		Numeric->SetIntPropertyValue(Numeric->ContainerPtrToValuePtr<void>(&InOutComponent), InMode);
	}
}

/** Adds an entity_metadata_test_payload_component named InName to InOutEntity (a prefab's root or an instance) with PayloadMode InMode. */
static verse::component* AddPayloadNamed(FName InName, int64 InMode, verse::entity& InOutEntity)
{
	UClass* Class = PayloadClass();
	if (Class == nullptr)
	{
		return nullptr;
	}
	verse::component* Component = NewObject<verse::component>(&InOutEntity, Class, InName, RF_Transactional | InOutEntity.GetMaskedFlags(RF_Public | RF_ArchetypeObject));
	if (!UE::SceneGraphAPI::AddComponent(&InOutEntity, Component) || Component->GetFName() != InName)
	{
		return nullptr;
	}
	// Set as the details panel sets it: recorded as an override, so that a prefab's compile keeps it
	if (const FProperty* Property = UE::EntityMetaData::Tests::Utils::FindByVerseName(Class, TEXT("PayloadMode")))
	{
		UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*Property, [Component, InMode]() { SetPayloadMode(InMode, *Component); }, *Component);
	}
	return Component;
}

/**
 * Adds an entity_metadata_test_key_component (ComponentTestSuite) named InName to InOutEntity: a second component, of another key type than the
 * payload.
 */
static verse::component* AddKeyComponentNamed(FName InName, verse::entity& InOutEntity)
{
	UClass* Class = UE::EntityMetaData::Tests::Utils::FindComponentTestSuiteClass(TEXT("entity_metadata_test_key_component"));
	if (Class == nullptr)
	{
		return nullptr;
	}
	verse::component* Component = NewObject<verse::component>(&InOutEntity, Class, InName, RF_Transactional | InOutEntity.GetMaskedFlags(RF_Public | RF_ArchetypeObject));
	return UE::SceneGraphAPI::AddComponent(&InOutEntity, Component) && Component->GetFName() == InName ? Component : nullptr;
}

static int64 GetPayloadMode(const verse::component& InComponent)
{
	const FNumericProperty* Numeric = CastField<FNumericProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(InComponent.GetClass(), TEXT("PayloadMode")));
	return Numeric != nullptr ? Numeric->GetSignedIntPropertyValue(Numeric->ContainerPtrToValuePtr<void>(&InComponent)) : -1;
}

static verse::entity* FindLevelChild(UWorld& InWorld, const TCHAR* InName)
{
	ALevelEntity* LevelActor = ALevelEntity::GetOrCreateLevelEntityActor(InWorld.PersistentLevel);
	if (LevelActor == nullptr)
	{
		return nullptr;
	}
	for (TNonNullPtr<verse::entity> Child : LevelActor->GetLevelEntity()->GetEntities())
	{
		if (UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Child->GetFName()) == FName(InName))
		{
			return Child.Get();
		}
	}
	return nullptr;
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

/** Saves the dirty packages of the run's folder except the prefabs' (and their external packages): the map and its entities only. */
static bool SaveMapOnly()
{
	TArray<UPackage*> Packages;
	const FString PrefabPrefix = GFolder / TEXT("ST_Prefab_");
	for (TObjectIterator<UPackage> It; It; ++It)
	{
		const FString Name = It->GetName();
		if (It->IsDirty() && Name.StartsWith(GFolder + TEXT("/")) && !Name.StartsWith(PrefabPrefix) && !Name.Contains(TEXT("/ST_Prefab_")))
		{
			Packages.Add(*It);
		}
	}
	return !Packages.IsEmpty() && UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ true);
}

/** A new map saved in the run's folder with one instance per spec (instance name, prefab), saved. */
static UWorld* MakeMap(FAutomationTestBase& InTest, TConstArrayView<TPair<const TCHAR*, UEntityPrefab*>> InInstances)
{
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Map saved (first)"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPackage())))
	{
		return nullptr;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	for (const TPair<const TCHAR*, UEntityPrefab*>& Spec : InInstances)
	{
		verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Spec.Value->GeneratedClass)).SetEntityName(Spec.Key));
		InTest.TestNotNull(*FString::Printf(TEXT("%s placed"), Spec.Key), Instance);
	}
	return World;
}

/** An entity's components as "name class", sorted. */
static FString Describe(TArray<FString> InComponents)
{
	InComponents.Sort();
	return FString::Join(InComponents, TEXT(", "));
}

static FString ObserveLive(const verse::entity& InEntity)
{
	TArray<FString> Components;
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		Components.Add(FString::Printf(TEXT("%s %s"), *Component->GetFName().ToString(), *Component->GetClass()->GetName()));
	}
	return Describe(MoveTemp(Components));
}

/** The components the map's metadata composes for each of its entities named with InPrefix, read from the files (class metadata reset). */
static TMap<FString, FString> ReadMapMetaData(FAutomationTestBase& InTest, const TCHAR* InPrefix, const TCHAR* InLabel)
{
	using namespace UE::EntityMetaData;
	TMap<FString, FString> Observed;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	if (!InTest.TestNotNull(TEXT("Class metadata"), ClassMetaData))
	{
		return Observed;
	}
	ClassMetaData->Reset();
	FScanOptions Options;
	Options.ClassProvider = ClassMetaData;
	FEntityMetaDataStore Store;
	FScanResult ScanResult;
	if (!InTest.TestTrue(*FString::Printf(TEXT("%s: the map's metadata was read"), InLabel), ScanPackageMetaData(MapFilename(), FName(*MapPackage()), Options, Store, &ScanResult)))
	{
		return Observed;
	}
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
	{
		const FString Name = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree->GetName(Entity)).ToString();
		if (!Name.StartsWith(InPrefix))
		{
			return;
		}
		TArray<FString> Components;
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		if (const FEntityMetaDataComposedRecord* Record = Read::FindComposedRecord(*Tree, Entity))
		{
			TArray<TPair<FName, FTopLevelAssetPath>> Classes;
			Read::GetComponentClasses(*Record, Classes);
			for (const TPair<FName, FTopLevelAssetPath>& Component : Classes)
			{
				Components.Add(FString::Printf(TEXT("%s %s"), *Component.Key.ToString(), *Component.Value.GetAssetName().ToString()));
			}
		}
		const FString Issues = Tree->HasStoreEntity(Entity) ? LexToString(Store.GetEntityIssues(Tree->GetStoreEntityId(Entity))) : FString(TEXT("(no record)"));
		UE_LOGF(LogTemp, Display, "[SaveableTemplate] %ls: metadata %ls: %ls; issues %ls", InLabel, *Name, *Describe(Components), *Issues);
		Observed.Add(Name, Describe(MoveTemp(Components)));
	});
	return Observed;
}

/**
 * Reads the map's metadata, then loads the map as the editor opens it, and checks for each of InNames that the metadata lists the components
 * loading gives. With bInSession (the prefab still in memory, holding a component its file does not), the two are only reported: loading in
 * the session instances from the prefab in memory, while the metadata is read from the files, the prefab's included (the store mirrors what
 * is saved). Returns what loading gives, per instance.
 */
static TMap<FString, FString> CompareWithLoading(FAutomationTestBase& InTest, const TCHAR* InPrefix, TConstArrayView<const TCHAR*> InNames, const TCHAR* InLabel, bool bInSession = false)
{
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	const TMap<FString, FString> FromMetaData = ReadMapMetaData(InTest, InPrefix, InLabel);
	TMap<FString, FString> FromLoading;
	UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename());
	if (!InTest.TestNotNull(*FString::Printf(TEXT("%s: the map loads"), InLabel), World))
	{
		return FromLoading;
	}
	for (const TCHAR* Name : InNames)
	{
		const verse::entity* Loaded = FindLevelChild(*World, Name);
		if (!InTest.TestNotNull(*FString::Printf(TEXT("%s: %s loads"), InLabel, Name), Loaded))
		{
			continue;
		}
		const FString Live = ObserveLive(*Loaded);
		UE_LOGF(LogTemp, Display, "[SaveableTemplate] %ls: loading %ls: %ls", InLabel, Name, *Live);
		FromLoading.Add(Name, Live);
		const FString* Observed = FromMetaData.Find(Name);
		if (InTest.TestNotNull(*FString::Printf(TEXT("%s: %s: the metadata lists the instance"), InLabel, Name), Observed))
		{
			if (!bInSession)
			{
				InTest.TestEqual(*FString::Printf(TEXT("%s: %s: the metadata agrees with loading"), InLabel, Name), *Observed, Live);
			}
			else if (*Observed != Live)
			{
				InTest.AddInfo(FString::Printf(TEXT("%s: %s: loading from the prefab in memory gives '%s', the metadata (the prefab's file) '%s'."), InLabel, Name, *Live, **Observed));
			}
		}
	}
	return FromLoading;
}

static bool HasComponentNamed(const FString& InObserved, const TCHAR* InName)
{
	TArray<FString> Parts;
	InObserved.ParseIntoArray(Parts, TEXT(", "));
	return Parts.ContainsByPredicate([InName](const FString& Part) { return Part.StartsWith(FString(InName) + TEXT(" ")); });
}

static UE::EntityMetaData::Tests::Utils::FSessionResetSpec ResetSpec()
{
	return UE::EntityMetaData::Tests::Utils::FSessionResetSpec
	{
		.PackageRoots = { GFolder },
		.ClassNameTokens = { TEXT("ST_Prefab_") },
		.RescanPaths = { GFolder },
	};
}

} // namespace UE::EntityMetaData::Tests::SaveableTemplate

/**
 * Which of a prefab's template components the record of an instance takes as inherited, in three sub-checks on one map. Each sub-check
 * makes its prefabs in the test's one folder; the map holds the instances of all of them, edited per sub-check and saved once.
 *
 * Parity.SaveableTemplate.ForcedTransient: a template component the prefab's own save forces transient (entity_metadata_test_payload_component
 * PayloadMode 4, a save override as content makes for objects it owns, FObjectSaveOverride::bForceTransient). The prefab's file does not
 * hold that component, while in memory the component stays a saveable component of the prefab. The map's save asks the saveable test about
 * the object in memory, which knows only the map's own save overrides, so the instances' records take the component as inherited. Content:
 * a prefab PF (ST_Prefab_PF) with two components, Kept (a key test component) and Forced (the payload component, mode 4), and four
 * instances of PF:
 * - ST_Untouched: no edit;
 * - ST_RemovedForced: deletes Forced;
 * - ST_EditedForced: sets Forced's PayloadMode to 5;
 * - ST_RemovedKept: deletes Kept (the control).
 * After a session reset (PF loaded from its file, without Forced), the metadata agrees with loading for every instance, ST_EditedForced's
 * own Forced included, which loading drops with its archetype. In the session (PF in memory, with Forced), loading gives Forced to every
 * instance but ST_RemovedForced, while the metadata, read from PF's file, does not: reported, not checked.
 *
 * Parity.SaveableTemplate.FindArchetype: RecordLoadingRules::FindArchetypeComponent pairs an instance's component with a template component
 * the prefab does not save, as loading pairs them (loading's archetype lookup does not look at RF_Transient), while the record inherits only
 * what the prefab's file gives. Content: a prefab PA (ST_Prefab_PA) with two components, Kept (a key test component) and T (the payload
 * component); T is made RF_Transient in memory before PA's save, so PA's file does not hold T. Two instances of PA placed afterwards:
 * - ST_FA_A keeps its T as instancing gives it (T's flags logged);
 * - ST_FA_B clears RF_Transient on its T and sets T's PayloadMode to 5, so the map's save writes ST_FA_B's T.
 * After a session reset (PA loaded from its file, without T), the metadata agrees with loading. In the session (PA in memory, with T),
 * loading gives both instances T, while the metadata, read from PA's file, does not: reported, not checked.
 *
 * Parity.SaveableTemplate.DirtyPrefab: a prefab edited in memory and saved after the level. Content: two prefabs PS and PN, each with Kept
 * (a key test component), and one instance of each (ST_SavedLater of PS, ST_NeverSaved of PN), all saved. Then, in a new session, PS and PN
 * each gain a payload component Lights in memory (not saved yet), and each instance deletes Lights. The map is saved first: the map's save
 * asks the saveable test about the prefabs' in-memory Lights, so each instance's record removes Lights. PS is then saved; PN never is (PN's
 * edit is lost with the session). After a session reset (both prefabs loaded from their files), the metadata of both instances lists no
 * Lights, as loading:
 * - ST_SavedLater: PS's file has Lights, and the instance's removal drops Lights;
 * - ST_NeverSaved: PN's file has no Lights, and the removal of a name PN does not hold is dropped on read.
 * Reading the prefab's file at the map's save instead would leave Lights on ST_SavedLater in the metadata.
 *
 * The steps: the prefabs, the map and its edits, its save and the in-session comparisons; a session reset; the comparisons of
 * ForcedTransient and FindArchetype after the reset, then DirtyPrefab's in-memory edits, which save the map again; a session reset; the
 * comparison of DirtyPrefab. DirtyPrefab's edits come after the other two sub-checks' last comparison, since its save of the map would
 * otherwise write their instances' records again, in a session where PF and PA are loaded from their files.
 *
 * Every event a sub-check adds has the sub-check's name for its context. A sub-check that stops at a failed condition runs none of its
 * later steps; the other sub-checks go on. The steps all sub-checks share (the map, its save, the session resets) end the test when they
 * fail.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSaveableTemplateTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.SaveableTemplate", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataSaveableTemplateTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::SaveableTemplate;
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SaveableTemplate"));
	TGuardValue<FString> FolderGuard(GFolder, TestContent.GetPackagePath());
	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("EntityFrameworkTests"), TEXT("the saveable template (its payload component)")))
	{
		return true;
	}
	UTEST_NOT_NULL("The test payload component class (ComponentTestSuite)", PayloadClass());

	const TCHAR* const ForcedTransient = TEXT("Parity.SaveableTemplate.ForcedTransient");
	const TCHAR* const FindArchetype = TEXT("Parity.SaveableTemplate.FindArchetype");
	const TCHAR* const DirtyPrefab = TEXT("Parity.SaveableTemplate.DirtyPrefab");
	bool bForcedTransientRuns = true;
	bool bFindArchetypeRuns = true;
	bool bDirtyPrefabRuns = true;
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

	const TCHAR* const ForcedNames[] = { TEXT("ST_Untouched"), TEXT("ST_RemovedForced"), TEXT("ST_EditedForced"), TEXT("ST_RemovedKept") };
	const TCHAR* const FindArchetypeNames[] = { TEXT("ST_FA_A"), TEXT("ST_FA_B") };
	const TCHAR* const DirtyNames[] = { TEXT("ST_SavedLater"), TEXT("ST_NeverSaved") };
	{
		TStrongObjectPtr<UEntityPrefab> PF;
		TStrongObjectPtr<UEntityPrefab> PA;
		UEntityPrefab* PS = nullptr;
		UEntityPrefab* PN = nullptr;
		RunStep(ForcedTransient, bForcedTransientRuns, [&]() -> bool
		{
			PF.Reset(MakePrefab(TEXT("PF")));
			UTEST_TRUE("P created", PF.IsValid());
			UTEST_NOT_NULL("P adds Kept", AddKeyComponentNamed(TEXT("Kept"), *PrefabRootOf(PF.Get())));
			UTEST_NOT_NULL("P adds Forced", AddPayloadNamed(TEXT("Forced"), 4, *PrefabRootOf(PF.Get())));
			FKismetEditorUtilities::CompileBlueprint(PF.Get(), EBlueprintCompileOptions::SkipSave);
			verse::component* Forced = FindComponentNamed(*PrefabRootOf(PF.Get()), TEXT("Forced"));
			UTEST_NOT_NULL("P's default object holds Forced after the compile", Forced);
			UTEST_EQUAL("Forced keeps PayloadMode 4 through the compile", GetPayloadMode(*Forced), static_cast<int64>(4));
			UTEST_TRUE("P saved", SavePrefab(*PF, /*bCompile*/ false));
			UE_LOGF(LogTemp, Display, "[SaveableTemplate] forced: P in memory after its save: %ls", *ObserveLive(*PrefabRootOf(PF.Get())));
			UTEST_NOT_NULL("Forced stays in memory after P's save", FindComponentNamed(*PrefabRootOf(PF.Get()), TEXT("Forced")));
			return true;
		});
		RunStep(FindArchetype, bFindArchetypeRuns, [&]() -> bool
		{
			PA.Reset(MakePrefab(TEXT("PA")));
			UTEST_TRUE("P created", PA.IsValid());
			UTEST_NOT_NULL("P adds Kept", AddKeyComponentNamed(TEXT("Kept"), *PrefabRootOf(PA.Get())));
			UTEST_NOT_NULL("P adds T", AddPayloadNamed(TEXT("T"), 0, *PrefabRootOf(PA.Get())));
			FKismetEditorUtilities::CompileBlueprint(PA.Get(), EBlueprintCompileOptions::SkipSave);
			verse::component* Template = FindComponentNamed(*PrefabRootOf(PA.Get()), TEXT("T"));
			UTEST_NOT_NULL("P's default object holds T after the compile", Template);
			Template->SetFlags(RF_Transient);
			UTEST_TRUE("P saved", SavePrefab(*PA, /*bCompile*/ false));
			// The save compiles the prefab again: its default object's components are new objects, the flag carried over
			const verse::component* AfterSave = FindComponentNamed(*PrefabRootOf(PA.Get()), TEXT("T"));
			UTEST_TRUE("T stays in memory, transient", AfterSave != nullptr && AfterSave->HasAnyFlags(RF_Transient));
			return true;
		});
		RunStep(DirtyPrefab, bDirtyPrefabRuns, [&]() -> bool
		{
			PS = MakePrefab(TEXT("PS"));
			PN = MakePrefab(TEXT("PN"));
			UTEST_NOT_NULL("PS created", PS);
			UTEST_NOT_NULL("PS and PN created", PN);
			UTEST_NOT_NULL("PS adds Kept", AddKeyComponentNamed(TEXT("Kept"), *PrefabRootOf(PS)));
			UTEST_NOT_NULL("PN adds Kept", AddKeyComponentNamed(TEXT("Kept"), *PrefabRootOf(PN)));
			UTEST_TRUE("PS saved", SavePrefab(*PS));
			UTEST_TRUE("PN saved", SavePrefab(*PN));
			return true;
		});

		// One map with the instances of every sub-check whose prefabs were made
		TArray<TPair<const TCHAR*, UEntityPrefab*>> Instances;
		if (bForcedTransientRuns)
		{
			for (const TCHAR* Name : ForcedNames)
			{
				Instances.Emplace(Name, PF.Get());
			}
		}
		if (bFindArchetypeRuns)
		{
			for (const TCHAR* Name : FindArchetypeNames)
			{
				Instances.Emplace(Name, PA.Get());
			}
		}
		if (bDirtyPrefabRuns)
		{
			Instances.Emplace(DirtyNames[0], PS);
			Instances.Emplace(DirtyNames[1], PN);
		}
		UWorld* World = MakeMap(*this, Instances);
		UTEST_NOT_NULL("The map", World);
		RunStep(ForcedTransient, bForcedTransientRuns, [&]() -> bool
		{
			verse::entity* RemovedForced = FindLevelChild(*World, ForcedNames[1]);
			verse::entity* EditedForced = FindLevelChild(*World, ForcedNames[2]);
			verse::entity* RemovedKept = FindLevelChild(*World, ForcedNames[3]);
			UTEST_NOT_NULL("ST_RemovedForced found", RemovedForced);
			UTEST_NOT_NULL("ST_EditedForced found", EditedForced);
			UTEST_NOT_NULL("The instances", RemovedKept);
			UTEST_TRUE("ST_RemovedForced deletes Forced", UE::SceneGraphAPI::RemoveComponent(RemovedForced, FindComponentNamed(*RemovedForced, TEXT("Forced"))));
			verse::component* Edited = FindComponentNamed(*EditedForced, TEXT("Forced"));
			UTEST_NOT_NULL("ST_EditedForced has Forced", Edited);
			const FProperty* Mode = UE::EntityMetaData::Tests::Utils::FindByVerseName(Edited->GetClass(), TEXT("PayloadMode"));
			UTEST_NOT_NULL("PayloadMode", Mode);
			UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*Mode, [Edited]() { SetPayloadMode(5, *Edited); }, *Edited);
			UTEST_TRUE("ST_RemovedKept deletes Kept", UE::SceneGraphAPI::RemoveComponent(RemovedKept, FindComponentNamed(*RemovedKept, TEXT("Kept"))));
			return true;
		});
		RunStep(FindArchetype, bFindArchetypeRuns, [&]() -> bool
		{
			verse::entity* A = FindLevelChild(*World, FindArchetypeNames[0]);
			verse::entity* B = FindLevelChild(*World, FindArchetypeNames[1]);
			UTEST_NOT_NULL("ST_FA_A found", A);
			UTEST_NOT_NULL("The instances", B);
			verse::component* TA = FindComponentNamed(*A, TEXT("T"));
			verse::component* TB = FindComponentNamed(*B, TEXT("T"));
			UE_LOGF(LogTemp, Display, "[SaveableTemplate] findarchetype: placed A: %ls (T %ls); B: %ls", *ObserveLive(*A), TA != nullptr ? (TA->HasAnyFlags(RF_Transient) ? TEXT("transient") : TEXT("not transient")) : TEXT("absent"), *ObserveLive(*B));
			UTEST_NOT_NULL("ST_FA_B has T", TB);
			const FProperty* Mode = UE::EntityMetaData::Tests::Utils::FindByVerseName(TB->GetClass(), TEXT("PayloadMode"));
			UTEST_NOT_NULL("PayloadMode", Mode);
			TB->ClearFlags(RF_Transient);
			UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*Mode, [TB]() { SetPayloadMode(5, *TB); }, *TB);
			return true;
		});
		UTEST_TRUE("The map saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ GFolder }, /*bSaveMapPackages*/ true));

		RunStep(ForcedTransient, bForcedTransientRuns, [&]() -> bool
		{
			CompareWithLoading(*this, TEXT("ST_"), ForcedNames, TEXT("Forced, in the session"), /*bInSession*/ true);
			return true;
		});
		RunStep(FindArchetype, bFindArchetypeRuns, [&]() -> bool
		{
			CompareWithLoading(*this, TEXT("ST_"), FindArchetypeNames, TEXT("FindArchetype, in the session"), /*bInSession*/ true);
			return true;
		});
	}
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, ResetSpec(), TEXT("SaveableTemplate after authoring"));
	RunStep(ForcedTransient, bForcedTransientRuns, [&]() -> bool
	{
		const UEntityPrefab* P = LoadPrefab(TEXT("PF"));
		UTEST_NOT_NULL("P loads from its file", P);
		UE_LOGF(LogTemp, Display, "[SaveableTemplate] forced: P loaded from its file: %ls", *ObserveLive(*PrefabRootOf(P)));
		TestNull(TEXT("P's file does not hold Forced (the save override works)"), FindComponentNamed(*PrefabRootOf(P), TEXT("Forced")));
		CompareWithLoading(*this, TEXT("ST_"), ForcedNames, TEXT("Forced, after the session reset"));
		return true;
	});
	RunStep(FindArchetype, bFindArchetypeRuns, [&]() -> bool
	{
		const UEntityPrefab* P = LoadPrefab(TEXT("PA"));
		UTEST_NOT_NULL("P loads from its file", P);
		UE_LOGF(LogTemp, Display, "[SaveableTemplate] findarchetype: P loaded from its file: %ls", *ObserveLive(*PrefabRootOf(P)));
		TestNull(TEXT("P's file does not hold T"), FindComponentNamed(*PrefabRootOf(P), TEXT("T")));
		CompareWithLoading(*this, TEXT("ST_"), FindArchetypeNames, TEXT("FindArchetype, after the session reset"));
		return true;
	});
	RunStep(DirtyPrefab, bDirtyPrefabRuns, [&]() -> bool
	{
		// The comparisons above leave the map open: closed first, so that it is loaded here as the editor opens it
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename());
		UTEST_NOT_NULL("The map loads", World);
		TStrongObjectPtr<UEntityPrefab> PS(LoadPrefab(TEXT("PS")));
		TStrongObjectPtr<UEntityPrefab> PN(LoadPrefab(TEXT("PN")));
		UTEST_TRUE("PS and PN load", PS.IsValid() && PN.IsValid());
		for (UEntityPrefab* Prefab : { PS.Get(), PN.Get() })
		{
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds Lights in memory"), *Prefab->GetName()), AddPayloadNamed(TEXT("Lights"), 0, *PrefabRootOf(Prefab)));
			FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
		}
		World = GEditor->GetEditorWorldContext().World();
		for (const TCHAR* Name : DirtyNames)
		{
			verse::entity* Instance = FindLevelChild(*World, Name);
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s found"), Name), Instance);
			UE_LOGF(LogTemp, Display, "[SaveableTemplate] dirty: %ls after the prefab's in-memory edit: %ls", Name, *ObserveLive(*Instance));
			verse::component* Lights = FindComponentNamed(*Instance, TEXT("Lights"));
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s inherits Lights from the prefab in memory"), Name), Lights);
			UTEST_TRUE(*FString::Printf(TEXT("%s deletes Lights"), Name), UE::SceneGraphAPI::RemoveComponent(Instance, Lights));
		}
		UTEST_TRUE("The map saved before the prefabs", SaveMapOnly());
		UTEST_TRUE("PS saved after the map", SavePrefab(*PS, /*bCompile*/ false));
		UTEST_TRUE("PN is not saved: still dirty", PN->GetPackage()->IsDirty());
		return true;
	});
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, ResetSpec(), TEXT("SaveableTemplate after the DirtyPrefab edits"));
	RunStep(DirtyPrefab, bDirtyPrefabRuns, [&]() -> bool
	{
		const UEntityPrefab* PS = LoadPrefab(TEXT("PS"));
		const UEntityPrefab* PN = LoadPrefab(TEXT("PN"));
		UTEST_NOT_NULL("PS loads from its file", PS);
		UTEST_NOT_NULL("PS and PN load from their files", PN);
		TestNotNull(TEXT("PS's file holds Lights"), FindComponentNamed(*PrefabRootOf(PS), TEXT("Lights")));
		TestNull(TEXT("PN's file holds no Lights"), FindComponentNamed(*PrefabRootOf(PN), TEXT("Lights")));
		const TMap<FString, FString> FromLoading = CompareWithLoading(*this, TEXT("ST_"), DirtyNames, TEXT("Dirty prefab, after the session reset"));
		for (const TCHAR* Name : DirtyNames)
		{
			if (const FString* Live = FromLoading.Find(Name))
			{
				TestFalse(*FString::Printf(TEXT("%s: loading gives no Lights"), Name), HasComponentNamed(*Live, TEXT("Lights")));
			}
		}
		return true;
	});
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, ResetSpec(), TEXT("SaveableTemplate end"));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
