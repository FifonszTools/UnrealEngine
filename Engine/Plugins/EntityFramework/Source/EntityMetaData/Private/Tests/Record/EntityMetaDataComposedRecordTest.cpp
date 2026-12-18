// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "Engine/World.h"
#include "EntityClassMetaData.h"
#include "Compose/EntityMetaDataComposePrivate.h"
#include "Read/EntityMetaDataResolve.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "EntityPrefab.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "EntityMetaDataTestHooksPrivate.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "LevelEntity.h"
#include "MetaData/MeshComponentMetaData.h"
#include "Tests/EntityMetaDataGymReadersTest.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "MetaData/Read/TransformComponentMetaData.h"
#include "Compose/EntityMetaDataCompose.h"
#include "Compose/EntityMetaDataPrefabLevels.h"
#include "MetaData/Compose/EntityMetaDataComposeEntityRecordLevel.h"
#include "MetaData/Compose/EntityMetaDataComposeLevelReport.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/MeshComponentMetaDataMaterials.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "Tests/Compose/EntityMetaDataComposeTestHooks.h"
#include "Tests/EntityMetaDataTestTypes.h"
#include "TransformEntityComponent.h"
#include "Misc/ScopeExit.h"
#include "SceneGraphUtil.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#include <type_traits>

/*
 * The saved record (FEntityMetaDataSavedRecord) and the composed record (FEntityMetaDataComposedRecord) are unrelated types, and the folded
 * header derives from the saved one: passing one record where the other is expected, or a saved header where a folded one is expected,
 * does not compile. Checked here at compile time, by every build of the tests.
 */
namespace UE::EntityMetaData::Tests::ComposedRecord
{

static_assert(!std::is_convertible_v<const FEntityMetaDataSavedRecord&, const FEntityMetaDataComposedRecord&>, "A saved record is not a composed record");
static_assert(!std::is_convertible_v<const FEntityMetaDataComposedRecord&, const FEntityMetaDataSavedRecord&>, "A composed record is not a saved record");
static_assert(!std::is_convertible_v<const FEntityMetaDataSavedComponentHeader*, const FEntityMetaDataComponentHeader*>, "A saved header is not a folded header");
static_assert(std::is_convertible_v<const FEntityMetaDataComponentHeader*, const FEntityMetaDataSavedComponentHeader*>, "A folded header is a saved header (the part its bytes are a delta of)");

template <typename T>
constexpr bool CanBeComposedInto = requires(T& Out, const FEntityMetaDataSavedRecord& LevelRecord) { UE::EntityMetaData::Compose::ComposeEntityRecordLevel(nullptr, LevelRecord, Out); };
static_assert(CanBeComposedInto<FEntityMetaDataComposedRecord>, "ComposeEntityRecordLevel composes into a composed record");
static_assert(!CanBeComposedInto<FEntityMetaDataSavedRecord>, "ComposeEntityRecordLevel does not compose into a saved record");

template <typename T>
constexpr bool CanBeComposedOver = requires(FEntityMetaDataComposedRecord& Out, const T* Inherited, const FEntityMetaDataSavedRecord& LevelRecord) { UE::EntityMetaData::Compose::ComposeEntityRecordLevel(Inherited, LevelRecord, Out); };
static_assert(CanBeComposedOver<FEntityMetaDataComposedRecord>, "ComposeEntityRecordLevel composes over a composed record");
static_assert(!CanBeComposedOver<FEntityMetaDataSavedRecord>, "ComposeEntityRecordLevel does not compose over a saved record");

template <typename T>
constexpr bool HasLevelOperations = requires(const T& Level, TMap<FName, EOverriddenPropertyOperation>& Out) { UE::EntityMetaData::Record::DecodeLevelComponentOperations(Level, TConstArrayView<FName>(), Out); };
static_assert(HasLevelOperations<FEntityMetaDataSavedRecord>, "A level's operations come from its saved record");
static_assert(!HasLevelOperations<FEntityMetaDataComposedRecord>, "A composed record has no operations of its own level");

template <typename T>
constexpr bool HasLocalTransform = requires(const T& Record, FEntityMetaDataTransformComponentValues& Out) { UE::EntityMetaData::Read::BuildTransformComponentValues(Record, Out); };
static_assert(HasLocalTransform<FEntityMetaDataComposedRecord>, "The transform reader reads a composed record");
static_assert(!HasLocalTransform<FEntityMetaDataSavedRecord>, "The transform reader does not read a saved record");

template <typename T>
constexpr bool CanFindMeshComponent = requires(const T& Record) { Record.template FindComponentOfKeyType<verse::mesh_component>(); };
static_assert(CanFindMeshComponent<FEntityMetaDataComposedRecord>, "The mesh component is found in a composed record");
static_assert(!CanFindMeshComponent<FEntityMetaDataSavedRecord>, "The mesh component is not looked up in a saved record");

template <typename T>
constexpr bool HasMeshValues = requires(const T& Record, FEntityMetaDataMeshComponentValues& Out) { UE::EntityMetaData::Read::Private::ReadComponentValues(Record, UE::EntityMetaData::EIssue::None, Out); };
static_assert(HasMeshValues<FEntityMetaDataComposedRecord>, "The mesh reader reads a composed record");
static_assert(!HasMeshValues<FEntityMetaDataSavedRecord>, "The mesh reader does not read a saved record");

template <typename T>
constexpr bool CanBuildMaterialInstances = requires(const T& Materials, const UObject& MeshAsset, TArray<TObjectPtr<UMaterialInterface>>& Out) { UE::EntityMetaData::Read::BuildMaterialInstances(Materials, MeshAsset, nullptr, Out); };
static_assert(CanBuildMaterialInstances<FEntityMetaDataMeshComponentMaterials>, "The material instances are built from the material values");
static_assert(!CanBuildMaterialInstances<FEntityMetaDataComposedRecord>, "The material instances are not built from a record");

static_assert(std::is_same_v<decltype(std::declval<const UE::EntityMetaData::FEntityMetaDataStore&>().FindComposedRecord(UE::EntityMetaData::FEntityMetaDataId())), const FEntityMetaDataComposedRecord*>, "The store gives composed records");
static_assert(std::is_same_v<decltype(UE::EntityMetaData::Read::FindComposedRecord(std::declval<const UE::EntityMetaData::Read::FResolvedEntityTree&>(), UE::EntityMetaData::Read::FResolvedEntityId())), const FEntityMetaDataComposedRecord*>, "The readers' record is a composed record");

/** A composed record whose only content is one removed component named InName: tells the values of a pool apart. */
static FEntityMetaDataComposedRecord MakeComposed(FName InName)
{
	FEntityMetaDataComposedRecord Composed;
	Composed.RemovedComponents.Add(InName);
	return Composed;
}

/** The removed component of the composed value at InIndex of InPool (MakeComposed); None when it has none. */
static FName GetComposedName(const UE::EntityMetaData::FMetadataPool& InPool, int32 InIndex)
{
	const FEntityMetaDataComposedRecord* Composed = InPool.GetComposedRecord(InIndex);
	return Composed != nullptr && !Composed->RemovedComponents.IsEmpty() ? Composed->RemovedComponents[0] : NAME_None;
}

} // namespace UE::EntityMetaData::Tests::ComposedRecord

int32 UE::EntityMetaData::Tests::Utils::CompareLevelComponentOperations(FAutomationTestBase& InTest, const UE::EntityMetaData::FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, const FString& InLabel, TMap<EOverriddenPropertyOperation, int32>& InOutNumByOperation)
{
	using namespace UE::EntityMetaData;
	int32 NumCompared = 0;
	InStore.ForEachEntity([&InTest, &InStore, InClassMetaData, &InLabel, &NumCompared, &InOutNumByOperation](FEntityMetaDataId Id)
	{
		const FEntityMetaDataSavedRecord* LevelRecord = InStore.FindMetadata<FEntityMetaDataSavedRecord>(Id);
		if (LevelRecord == nullptr || (!LevelRecord->Decoded.ExportClasses.IsSet() && !LevelRecord->ComponentsDelta.IsEmpty()))
		{
			return;
		}
		const FString Entity = FString::Printf(TEXT("%s '%s'"), *InLabel, *InStore.GetEntityPath(Id).ToString());
		// The operations the fold decodes for the record, in its report: the record folded again by compose's own function with the inputs
		// compose used, as the levels report folds it
		const FMetaDataUseScope UseScope;
		FEntityMetaDataComposedRecord Recomposed;
		Compose::FComposeLevelReport Report;
		Compose::Private::FClassLoadResultCache ClassLoadResults;
		ClassLoadResults.ClassMetaData = InClassMetaData;
		bool bBaseUnavailable = false;
		const Compose::Private::FPrefabInheritanceChain Chain = Compose::Private::MakeInheritanceChain(InStore, Id, InClassMetaData);
		const Compose::Private::FPrefabLevels Levels = Compose::Private::MakePrefabLevels(Chain, InClassMetaData);
		Compose::Private::ComposeRecord(Chain, Levels, *LevelRecord, InClassMetaData, ClassLoadResults, Recomposed, bBaseUnavailable, &Report);
		TMap<FName, EOverriddenPropertyOperation> Computed;
		// Compose reads nothing of the level (its base cannot be read): it decodes no operation either
		TArray<FName> InheritedNames;
		if (!Tests::Hooks::FindInheritedComponentNames(InStore, Id, InClassMetaData, InheritedNames))
		{
			InTest.TestTrue(*FString::Printf(TEXT("%s: the level's operations cannot be computed, and compose decodes none"), *Entity), Report.Operations.IsEmpty());
			return;
		}
		if (!InTest.TestTrue(*FString::Printf(TEXT("%s: the level's components decode"), *Entity), Tests::Hooks::GetLevelComponentOperations(InStore, Id, InClassMetaData, Computed)))
		{
			return;
		}
		InTest.TestEqual(*FString::Printf(TEXT("%s: the level's operations are the ones compose read"), *Entity), UE::EntityMetaData::Tests::Utils::DescribeLevelOperations(Computed), UE::EntityMetaData::Tests::Utils::DescribeLevelOperations(Report.Operations));
		++NumCompared;
		for (const TPair<FName, EOverriddenPropertyOperation>& Pair : Report.Operations)
		{
			++InOutNumByOperation.FindOrAdd(Pair.Value);
		}
	});
	return NumCompared;
}

/**
 * The record pool keeps its composed values in their own type (FMetadataPool::ComposedStruct):
 *   - a pool of saved records composes into FEntityMetaDataComposedRecord; the pool of a whole-value struct has no composed type, its
 *     elements are their own composed values;
 *   - before the pool's first compose an element has no composed value (never the element itself, which is another type);
 *   - once composed, each composed value stays at its element's index through additions (a new element starts default), swap removals,
 *     moves of the pool and a reset.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposedPoolTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Composed.Pool", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposedPoolTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::ComposedRecord;

	{
		FMetadataPool Pool(FEntityMetaDataExportClasses::StaticStruct());
		TestNull(TEXT("The pool of a whole-value struct has no composed type"), Pool.ComposedStruct.Get());
		Pool.AddDefaulted(0);
		TestTrue(TEXT("The pool of a whole-value struct gives its elements as their composed values"), Pool.GetComposed(0) == Pool.Get(0));
	}

	FMetadataPool Pool(FEntityMetaDataSavedRecord::StaticStruct());
	UTEST_TRUE("A pool of saved records composes into composed records", Pool.ComposedStruct.Get() == FEntityMetaDataComposedRecord::StaticStruct());
	for (int32 Owner = 0; Owner < 3; ++Owner)
	{
		Pool.AddDefaulted(Owner);
	}
	TestNull(TEXT("Before the first compose: no composed value, never the element"), Pool.GetComposed(1));
	TestEqual(TEXT("Before the first compose: nothing composed"), Pool.NumComposed, 0);

	// The first compose sizes the composed values to the elements
	for (int32 Index = 0; Index < 3; ++Index)
	{
		Pool.GetMutableComposedRecord(Index) = MakeComposed(FName(*FString::Printf(TEXT("C%d"), Index)));
	}
	TestEqual(TEXT("Composed: one value per element"), Pool.NumComposed, 3);
	TestEqual(TEXT("Composed: the value at its element's index"), GetComposedName(Pool, 2), FName(TEXT("C2")));

	// A new element starts with a default composed value until the next compose
	Pool.AddDefaulted(3);
	TestEqual(TEXT("An element added once composed: one value per element"), Pool.NumComposed, 4);
	TestEqual(TEXT("An element added once composed: a default composed value"), GetComposedName(Pool, 3), FName());

	// A swap removal moves the last composed value with its element
	Pool.GetMutableComposedRecord(3) = MakeComposed(TEXT("C3"));
	TestEqual(TEXT("Swap removal: the last element moved to the hole"), Pool.RemoveAtSwap(0), 3);
	TestEqual(TEXT("Swap removal: its composed value moved with it"), GetComposedName(Pool, 0), FName(TEXT("C3")));
	TestEqual(TEXT("Swap removal: the others stay"), GetComposedName(Pool, 1), FName(TEXT("C1")));
	TestEqual(TEXT("Swap removal: one value per element"), Pool.NumComposed, Pool.Count);

	// A move keeps the composed type and values
	FMetadataPool Moved(MoveTemp(Pool));
	TestTrue(TEXT("Moved: the composed type moves"), Moved.ComposedStruct.Get() == FEntityMetaDataComposedRecord::StaticStruct());
	TestEqual(TEXT("Moved: the values move"), GetComposedName(Moved, 2), FName(TEXT("C2")));

	Moved.Reset();
	TestEqual(TEXT("Reset: no element"), Moved.Count, 0);
	TestEqual(TEXT("Reset: no composed value"), Moved.NumComposed, 0);
	Moved.AddDefaulted(0);
	TestNull(TEXT("Reset: an element added after reads not composed"), Moved.GetComposed(0));
	return true;
}

/**
 * The store's record lookups, before and after a compose, and for an id that is no longer valid. A package that saves two entities: Truck_1
 * with a record of its own, and Lamp_1 with none.
 *   - HasSavedRecord:: true for Truck_1, false for Lamp_1 and for an invalid id;
 *   - GetSavedRecord: Truck_1's element, the record as saved;
 *   - before the store's first compose: FindComposedRecordIfComposed and FindOwnRemovedComponents give null without an ensure;
 *   - once composed: FindComposedRecord and FindComposedRecordIfComposed give the composed value, FindOwnRemovedComponents its removals;
 *   - an invalid id (Truck_1's id once its package is removed) and an entity without a record: null from every lookup, without an ensure.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposedStoreLookupsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Composed.StoreLookups", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposedStoreLookupsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::ComposedRecord;

	const FName PackageName(TEXT("/Temp/EntityMetaDataStoreLookups"));
	const FSoftObjectPath TruckPath(TEXT("/Temp/EntityMetaDataStoreLookups.EntityMetaDataStoreLookups:PersistentLevel.Truck_1"));
	const FSoftObjectPath LampPath(TEXT("/Temp/EntityMetaDataStoreLookups.EntityMetaDataStoreLookups:PersistentLevel.Lamp_1"));
	FPackageContents Contents;
	Contents.PackageName = PackageName;
	FPackageEntity& Truck = Contents.Entities.AddDefaulted_GetRef();
	Truck.Path = TruckPath;
	FEntityMetaDataSavedRecord TruckRecord;
	TruckRecord.bCreatedAtThisLevel = true;
	Truck.Metadata.AddDefaulted_GetRef().Value = FInstancedStruct::Make(TruckRecord);
	Contents.Entities.AddDefaulted_GetRef().Path = LampPath;

	FEntityMetaDataStore Store;
	Store.ApplyPackage(Contents);
	const FEntityMetaDataId TruckId = Store.FindEntity(TruckPath);
	const FEntityMetaDataId LampId = Store.FindEntity(LampPath);
	UTEST_TRUE("Both entities are in the store", Store.IsValid(TruckId) && Store.IsValid(LampId));
	TestTrue(TEXT("IsEntityUsable: Lamp_1, with no issue"), Store.IsEntityUsable(LampId));
	TestFalse(TEXT("IsEntityUsable: an id that names no entity of the store"), Store.IsEntityUsable(FEntityMetaDataId()));
	TestTrue(TEXT("HasSavedRecord:: Truck_1 has a record"), Store.HasSavedRecord(TruckId));
	TestFalse(TEXT("HasSavedRecord:: Lamp_1 has none"), Store.HasSavedRecord(LampId));
	const FMetadataRef* TruckRef = Store.GetMetadataRefs(TruckId).FindByPredicate([&Store](const FMetadataRef& Ref) { return Store.GetMetadataStruct(Ref) == FEntityMetaDataSavedRecord::StaticStruct(); });
	UTEST_NOT_NULL("Truck_1's record ref", TruckRef);
	const FEntityMetaDataSavedRecord* Saved = Store.GetSavedRecord(*TruckRef);
	TestTrue(TEXT("GetSavedRecord: the record as saved"), Saved != nullptr && Saved->bCreatedAtThisLevel);

	// Before the first compose: no composed value, asked without an ensure
	TestNull(TEXT("Before compose: FindComposedRecordIfComposed is null"), Store.FindComposedRecordIfComposed(TruckId));
	TestNull(TEXT("Before compose: FindOwnRemovedComponents is null"), Store.FindOwnRemovedComponents(TruckId));

	// Composed: the value ComposeDirtyEntities would write
	Store.GetMutableComposedRecord(*TruckRef) = MakeComposed(TEXT("Headlight"));
	const FEntityMetaDataComposedRecord* Composed = Store.FindComposedRecord(TruckId);
	TestTrue(TEXT("Composed: FindComposedRecord gives the composed value"), Composed != nullptr && Composed->RemovedComponents == TArray<FName>({ FName(TEXT("Headlight")) }));
	TestTrue(TEXT("Composed: FindComposedRecordIfComposed gives the same value"), Store.FindComposedRecordIfComposed(TruckId) == Composed);
	const TArray<FName>* Removed = Store.FindOwnRemovedComponents(TruckId);
	TestTrue(TEXT("Composed: FindOwnRemovedComponents gives the removals"), Removed != nullptr && Removed->Num() == 1);

	// An entity without a record
	TestNull(TEXT("No record: FindComposedRecord is null"), Store.FindComposedRecord(LampId));
	TestNull(TEXT("No record: FindComposedRecordIfComposed is null"), Store.FindComposedRecordIfComposed(LampId));
	TestNull(TEXT("No record: FindOwnRemovedComponents is null"), Store.FindOwnRemovedComponents(LampId));

	// An invalid id: Truck_1's id once its package is removed, and an id never set
	Store.RemovePackage(PackageName);
	TestFalse(TEXT("Removed: Truck_1's id is no longer valid"), Store.IsValid(TruckId));
	for (const FEntityMetaDataId Invalid : { TruckId, FEntityMetaDataId() })
	{
		TestFalse(TEXT("Invalid id: HasSavedRecord: is false"), Store.HasSavedRecord(Invalid));
		TestNull(TEXT("Invalid id: FindComposedRecord is null"), Store.FindComposedRecord(Invalid));
		TestNull(TEXT("Invalid id: FindComposedRecordIfComposed is null"), Store.FindComposedRecordIfComposed(Invalid));
		TestNull(TEXT("Invalid id: FindOwnRemovedComponents is null"), Store.FindOwnRemovedComponents(Invalid));
		TestNull(TEXT("Invalid id: FindOwnRemovedEntities is null"), Store.FindOwnRemovedEntities(Invalid));
	}
	return true;
}

/**
 * The object references of the composed values are indexed apart from the elements' (FEntityMetaDataStore::NumComposedReferencedObjects),
 * so that a garbage collection clears the composed references to the objects it destroys, which the store does not keep alive. A package
 * that saves Truck_1, with a record of its own, whose composed record holds two components, Body and Headlight, each with a payload that
 * references an object by hard pointer (a test payload type, FEntityMetaDataTestInner: a generated payload holds no hard reference to an
 * object that is not a subobject, but the composed component's Class is one, read the same way):
 *   - written: both objects are indexed, in the composed index only (the saved record references no object);
 *   - written again with Body referencing nothing: Body's object leaves the index;
 *   - written again with Body referencing an object only the store references, then a garbage collection: the object is destroyed, Body's
 *     reference is cleared without an unresolved path (composing rebuilds the composed values from the records), and the object leaves
 *     the index; Headlight keeps its reachable object; Truck_1 is reported once, for its owner to compose it again;
 *   - the package removed: nothing is indexed.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposedReferencesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Composed.ReleasesUnreachableReferences", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposedReferencesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	const FName PackageName(TEXT("/Temp/EntityMetaDataComposedReferences"));
	const FSoftObjectPath TruckPath(TEXT("/Temp/EntityMetaDataComposedReferences.EntityMetaDataComposedReferences:PersistentLevel.Truck_1"));
	FPackageContents Contents;
	Contents.PackageName = PackageName;
	FPackageEntity& Truck = Contents.Entities.AddDefaulted_GetRef();
	Truck.Path = TruckPath;
	Truck.Metadata.AddDefaulted_GetRef().Value = FInstancedStruct::Make(FEntityMetaDataSavedRecord());

	FEntityMetaDataStore Store;
	Store.ApplyPackage(Contents);
	const FEntityMetaDataId TruckId = Store.FindEntity(TruckPath);
	UTEST_TRUE("Truck_1 is in the store", Store.IsValid(TruckId));
	const FMetadataRef* FoundRef = Store.GetMetadataRefs(TruckId).FindByPredicate([&Store](const FMetadataRef& Ref) { return Store.GetMetadataStruct(Ref) == FEntityMetaDataSavedRecord::StaticStruct(); });
	UTEST_NOT_NULL("Truck_1's record ref", FoundRef);
	const FMetadataRef TruckRef = *FoundRef;

	// Truck_1's composed record as composing writes it: Body's payload references InBodyObject, Headlight's InHeadlightObject
	auto WriteComposed = [&Store, &TruckRef](UObject* InBodyObject, UObject* InHeadlightObject)
	{
		FEntityMetaDataComposedRecord& Composed = Store.GetMutableComposedRecord(TruckRef);
		Composed = FEntityMetaDataComposedRecord();
		FEntityMetaDataTestInner BodyPayload;
		BodyPayload.Hard = InBodyObject;
		Composed.Components.Add(FName(TEXT("Body"))).Payload = FInstancedStruct::Make(BodyPayload);
		FEntityMetaDataTestInner HeadlightPayload;
		HeadlightPayload.Hard = InHeadlightObject;
		Composed.Components.Add(FName(TEXT("Headlight"))).Payload = FInstancedStruct::Make(HeadlightPayload);
	};
	// The object Body's or Headlight's payload references, compared by pointer only: never read through, as it may be destroyed
	auto GetPayloadObject = [&Store, TruckId](const TCHAR* InComponentName) -> const TObjectPtr<UObject>*
	{
		const FEntityMetaDataComposedRecord* Composed = Store.FindComposedRecord(TruckId);
		const FEntityMetaDataComposedComponent* Component = Composed != nullptr ? Composed->Components.Find(FName(InComponentName)) : nullptr;
		const FEntityMetaDataTestInner* Payload = Component != nullptr ? Component->Payload.GetPtr<FEntityMetaDataTestInner>() : nullptr;
		return Payload != nullptr ? &Payload->Hard : nullptr;
	};

	const TStrongObjectPtr<UPackage> BodyObject(CreatePackage(TEXT("/Temp/EntityMetaDataComposedReferencesBody")));
	const TStrongObjectPtr<UPackage> HeadlightObject(CreatePackage(TEXT("/Temp/EntityMetaDataComposedReferencesHeadlight")));
	WriteComposed(BodyObject.Get(), HeadlightObject.Get());
	TestEqual(TEXT("Written: both objects are indexed"), Store.NumComposedReferencedObjects(), 2);
	TestEqual(TEXT("Written: the saved record references no object"), Store.NumReferencedObjects(), 0);

	WriteComposed(nullptr, HeadlightObject.Get());
	TestEqual(TEXT("Written again: only Headlight's object is indexed"), Store.NumComposedReferencedObjects(), 1);

	// Written and not indexed yet when the collection starts: the release indexes it first
	UPackage* Released = CreatePackage(TEXT("/Temp/EntityMetaDataComposedReferencesReleased"));
	const TWeakObjectPtr<UPackage> WeakReleased(Released);
	WriteComposed(Released, HeadlightObject.Get());
	Released = nullptr;
	TArray<FEntityMetaDataId> ComposeStale;
	{
		const FDelegateHandle Handle = FCoreUObjectDelegates::PostReachabilityAnalysis.AddLambda([&Store, &ComposeStale]()
		{
			Store.ReleaseUnreachableReferences(&ComposeStale);
		});
		ON_SCOPE_EXIT
		{
			FCoreUObjectDelegates::PostReachabilityAnalysis.Remove(Handle);
		};
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	}

	TestFalse(TEXT("Collected: the store did not keep Body's object alive"), WeakReleased.IsValid());
	const TObjectPtr<UObject>* BodyReference = GetPayloadObject(TEXT("Body"));
	const TObjectPtr<UObject>* HeadlightReference = GetPayloadObject(TEXT("Headlight"));
	UTEST_NOT_NULL("Collected: Body's payload is still there", BodyReference);
	UTEST_NOT_NULL("Collected: Headlight's payload is still there", HeadlightReference);
	TestTrue(TEXT("Collected: Body's reference is cleared"), *BodyReference == nullptr);
	TestTrue(TEXT("Collected: Headlight keeps its reachable object"), *HeadlightReference == HeadlightObject.Get());
	TArray<FSoftObjectPath> Unresolved;
	Store.GetUnresolvedObjectPaths(TruckId, FEntityMetaDataSavedRecord::StaticStruct(), Unresolved);
	TestTrue(TEXT("Collected: a composed reference leaves no unresolved path"), Unresolved.IsEmpty());
	TestEqual(TEXT("Collected: only Headlight's object is indexed"), Store.NumComposedReferencedObjects(), 1);
	// Reported for its owner to compose it again once the collection is over: its composed values no longer match its records
	TestEqual(TEXT("Collected: Truck_1 is reported as composed over an object now destroyed"), ComposeStale, TArray<FEntityMetaDataId>({ TruckId }));

	Store.RemovePackage(PackageName);
	TestEqual(TEXT("Removed package: nothing is indexed"), Store.NumComposedReferencedObjects(), 0);
	return true;
}

/**
 * A replaced object that only the composed values reference makes FEntityMetaDataStore::ReplaceObjectReferences compose the referencing
 * record again, its saved record unchanged. A package saves Truck_1 with a saved record that references no object; Truck_1's composed record
 * holds the component Body, whose class (FEntityMetaDataComposedComponent::Class) is UPackage, and Truck_1 is composed (not dirty):
 *   - a replacement of another class: nothing is reported, Truck_1 stays composed;
 *   - a replacement of UPackage by UObject: Truck_1 is reported as updated, is dirty for composing and is taken by TakeEntitiesToCompose; its
 *     composed record still names UPackage, as composing it again rebuilds it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposedReplacedObjectTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Composed.ReplacedObjectComposesAgain", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposedReplacedObjectTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	const FSoftObjectPath TruckPath(TEXT("/Temp/EntityMetaDataComposedReplaced.EntityMetaDataComposedReplaced:PersistentLevel.Truck_1"));
	FPackageContents Contents;
	Contents.PackageName = FName(TEXT("/Temp/EntityMetaDataComposedReplaced"));
	FPackageEntity& Truck = Contents.Entities.AddDefaulted_GetRef();
	Truck.Path = TruckPath;
	Truck.Metadata.AddDefaulted_GetRef().Value = FInstancedStruct::Make(FEntityMetaDataSavedRecord());

	FEntityMetaDataStore Store;
	Store.ApplyPackage(Contents);
	const FEntityMetaDataId TruckId = Store.FindEntity(TruckPath);
	UTEST_TRUE("Truck_1 is in the store", Store.IsValid(TruckId));
	const FMetadataRef* FoundRef = Store.GetMetadataRefs(TruckId).FindByPredicate([&Store](const FMetadataRef& Ref) { return Store.GetMetadataStruct(Ref) == FEntityMetaDataSavedRecord::StaticStruct(); });
	UTEST_NOT_NULL("Truck_1's record ref", FoundRef);

	// Truck_1 composed as composing leaves it: its composed record written, and taken out of the dirty list
	FEntityMetaDataComposedRecord& Composed = Store.GetMutableComposedRecord(*FoundRef);
	FEntityMetaDataComposedComponent& Body = Composed.Components.Add(FName(TEXT("Body")));
	Body.ClassPath = UPackage::StaticClass()->GetClassPathName();
	Body.Class = UPackage::StaticClass();
	TArray<FEntityMetaDataId> ToCompose;
	Store.TakeEntitiesToCompose(ToCompose);
	Store.ClearComposeDirty(TruckId);
	UTEST_FALSE("Composed: Truck_1 is not dirty", Store.IsComposeDirty(TruckId));
	TestEqual(TEXT("Composed: the saved record references no object"), Store.NumReferencedObjects(), 0);

	TMap<UObject*, UObject*> OtherReplacement;
	OtherReplacement.Add(UWorld::StaticClass(), UObject::StaticClass());
	FEntityMetaDataChanges OtherChanges;
	Store.ReplaceObjectReferences(OtherReplacement, &OtherChanges);
	TestTrue(TEXT("Another class replaced: nothing is reported"), OtherChanges.Updated.IsEmpty());
	TestFalse(TEXT("Another class replaced: Truck_1 is not dirty"), Store.IsComposeDirty(TruckId));

	TMap<UObject*, UObject*> BodyClassReplacement;
	BodyClassReplacement.Add(UPackage::StaticClass(), UObject::StaticClass());
	FEntityMetaDataChanges Changes;
	Store.ReplaceObjectReferences(BodyClassReplacement, &Changes);
	TestEqual(TEXT("Body's class replaced: Truck_1 is reported as updated"), Changes.Updated, TArray<FEntityMetaDataId>({ TruckId }));
	TestTrue(TEXT("Body's class replaced: Truck_1 is dirty for composing"), Store.IsComposeDirty(TruckId));
	ToCompose.Reset();
	Store.TakeEntitiesToCompose(ToCompose);
	TestEqual(TEXT("Body's class replaced: Truck_1 is taken to compose"), ToCompose, TArray<FEntityMetaDataId>({ TruckId }));
	const FEntityMetaDataComposedRecord* ComposedAfter = Store.FindComposedRecord(TruckId);
	const FEntityMetaDataComposedComponent* BodyAfter = ComposedAfter != nullptr ? ComposedAfter->Components.Find(FName(TEXT("Body"))) : nullptr;
	UTEST_NOT_NULL("Body's class replaced: Body is still composed", BodyAfter);
	TestTrue(TEXT("Body's class replaced: the composed record is not replaced"), BodyAfter->Class == UPackage::StaticClass());
	return true;
}

/**
 * The composed record carries the entity issues compose decided (FEntityMetaDataComposedRecord::Issues), and the next level's compose reads
 * only the NotRepresentable bit of its inherited record:
 *   - a level saved not representable composes with NotRepresentable;
 *   - a level composed over a record with NotRepresentable and StaleRecord gets NotRepresentable, not StaleRecord (a stale parent level does
 *     not make this level stale: that is InheritsStaleRecord, decided over the tree);
 *   - a level composed over a record with only StaleRecord has no issue (StaleRecord is not passed on).
 * And a level's operations are computed from the level's saved record alone (Record::DecodeLevelComponentOperations), also when the record was read
 * without its package's classes, a record that compose refuses.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposedIssuesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Composed.Issues", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposedIssuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	FEntityMetaDataSavedRecord Plain;
	Plain.Decoded.ExportClasses.Emplace();
	FEntityMetaDataSavedRecord NotRepresented = Plain;
	NotRepresented.bNotRepresentable = true;

	FEntityMetaDataComposedRecord Own;
	TestTrue(TEXT("A level saved not representable composes"), Compose::ComposeEntityRecordLevel(nullptr, NotRepresented, Own));
	TestTrue(TEXT("A level saved not representable: NotRepresentable"), Own.Issues == EIssue::NotRepresentable);

	FEntityMetaDataComposedRecord Inherited;
	Inherited.Issues = EIssue::NotRepresentable | EIssue::StaleRecord;
	FEntityMetaDataComposedRecord Derived;
	Compose::ComposeEntityRecordLevel(&Inherited, Plain, Derived);
	TestTrue(TEXT("Over a record not representable and stale: NotRepresentable only"), Derived.Issues == EIssue::NotRepresentable);

	Inherited.Issues = EIssue::StaleRecord;
	Compose::ComposeEntityRecordLevel(&Inherited, Plain, Derived);
	TestTrue(TEXT("Over a stale record: no issue"), Derived.Issues == EIssue::None);

	// A components delta naming one component the level adds, read without the package's classes: compose refuses it, the operations do not
	FEntityMetaDataSavedComponentLevelMap Components;
	Components.Components.Add(TEXT("Siren"));
	FEntityMetaDataSavedComponentLevelMap Inheriting;
	FOverriddenPropertySet Overrides;
	FOverriddenPropertyNode& Root = Overrides.GetRootOverriddenPropertyNode();
	Root.SetOperation(EOverriddenPropertyOperation::Modified);
	const FMapProperty* MapProperty = CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentLevelMap::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentLevelMap, Components)));
	FOverriddenPropertyNode* MapNode = Overrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, Root, FOverriddenPropertyNodeID(MapProperty));
	const FName Siren(TEXT("Siren"));
	Overrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Add, *MapNode, FOverriddenPropertyNodeID::FromMapKey(MapProperty->KeyProp, &Siren));
	FEntityMetaDataSavedRecord Unfilled;
	TArray<FName> Names;
	TArray<FSoftObjectPath> AssetPaths;
	{
		Record::FRecordTables Tables = Record::FRecordTables::ForWriting(Names, AssetPaths);
		UTEST_TRUE("The components delta is written", Record::EncodeStructDelta(*FEntityMetaDataSavedComponentLevelMap::StaticStruct(), &Components, &Inheriting, Overrides, Tables, Unfilled.ComponentsDelta.Bytes));
	}
	Unfilled.NameTable = Names;
	Unfilled.AssetPathTable = AssetPaths;
	TMap<FName, EOverriddenPropertyOperation> Operations;
	TestTrue(TEXT("Read without its package's classes: the operations are read"), Record::DecodeLevelComponentOperations(Unfilled, {}, Operations));
	TestTrue(TEXT("Read without its package's classes: the level adds Siren"), Operations.Num() == 1 && Operations.FindRef(Siren) == EOverriddenPropertyOperation::Add);
	AddExpectedMessagePlain(TEXT("was not read with its package's classes"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	FEntityMetaDataComposedRecord Refused;
	TestFalse(TEXT("Read without its package's classes: compose refuses it"), Compose::ComposeEntityRecordLevel(nullptr, Unfilled, Refused));
	return true;
}

/**
 * The operations the fold decodes for a level, before any class resolution (its report, Compose::FComposeLevelReport::Operations: what the levels
 * report shows), for every record of the gym's world and of every prefab template store the world reads, equal the operations decoded from the
 * record alone over the inherited component names compose reads the record over (Tests::Hooks::GetLevelComponentOperations, over the names
 * Tests::Hooks::FindInheritedComponentNames finds). The gym (the test map with one prefab per kind of
 * inheritance, PrepareGym) holds additions, modifications and removals of components, on instances, on derived prefab levels and through
 * nested prefabs. The levels composed over a prefab level's shadowed components (two components of one key type) are checked the same way
 * by Parity.ComponentStructure.
 */
bool FEntityMetaDataGymReadersTestBase::CheckLevelComponentOperations(const FGym& Gym)
{
	using namespace UE::EntityMetaData;

	const FString& MapFilename = Gym.MapFilename;
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);

	// Every store composed again: the prefab template stores as their classes are read again, the world's after
	ClassMetaData->Reset();
	WorldMetaData->Refresh();

	TMap<EOverriddenPropertyOperation, int32> NumByOperation;
	int32 NumCompared = UE::EntityMetaData::Tests::Utils::CompareLevelComponentOperations(*this, WorldMetaData->GetStore(), ClassMetaData, TEXT("World"), NumByOperation);
	ClassMetaData->ForEachCachedClass([this, ClassMetaData, &NumCompared, &NumByOperation](const FEntityClassMetaData& Class)
	{
		NumCompared += UE::EntityMetaData::Tests::Utils::CompareLevelComponentOperations(*this, Class.Templates, ClassMetaData, Class.ClassPath.ToString(), NumByOperation);
	});
	AddInfo(FString::Printf(TEXT("%d records compared: %d adds, %d modifications, %d removals"), NumCompared, NumByOperation.FindRef(EOverriddenPropertyOperation::Add), NumByOperation.FindRef(EOverriddenPropertyOperation::Modified), NumByOperation.FindRef(EOverriddenPropertyOperation::Remove)));
	TestTrue(TEXT("Records of the world and of the template stores were compared"), NumCompared > 10);
	TestTrue(TEXT("The gym's records add, modify and remove components"), NumByOperation.FindRef(EOverriddenPropertyOperation::Add) > 0 && NumByOperation.FindRef(EOverriddenPropertyOperation::Modified) > 0 && NumByOperation.FindRef(EOverriddenPropertyOperation::Remove) > 0);
	return true;
}


/**
 * A transform component that compose kept without values (its bytes could not be decoded) is present with an unknown value: the transform
 * reader answers Unavailable, not NotPresent, and the world transform of an entity under it is Unavailable too, rather than composed as if
 * the entity holding that component had no transform (identity).
 *
 * The store holds a map's entity A and its child A.B, each with a saved record; their composed records are then given what compose gives:
 * A a transform component with neither header nor payload, A.B a transform component with its values (its class defaults).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataTransformWithoutValuesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Composed.TransformWithoutValues", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataTransformWithoutValuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	static const TCHAR* const MapPackage = TEXT("/Temp/EntityMetaDataTransformWithoutValues");
	static const TCHAR* const APath = TEXT("/Temp/EntityMetaDataTransformWithoutValues.EntityMetaDataTransformWithoutValues:PersistentLevel.LevelEntity.A");
	static const TCHAR* const BPath = TEXT("/Temp/EntityMetaDataTransformWithoutValues.EntityMetaDataTransformWithoutValues:PersistentLevel.LevelEntity.A.B");

	const UE::EntityMetaData::Tests::Utils::FScopedMetaDataEnabled MetaDataEnabled;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The class metadata, which compose needs", ClassMetaData);
	FEntityMetaDataStore Store;
	FPackageContents Contents;
	Contents.PackageName = FName(MapPackage);
	for (const TCHAR* Path : { APath, BPath })
	{
		FPackageEntity& Entity = Contents.Entities.AddDefaulted_GetRef();
		Entity.Path = FSoftObjectPath(Path);
		Entity.Metadata.AddDefaulted_GetRef().Value = FInstancedStruct::Make(FEntityMetaDataSavedRecord());
	}
	Store.ApplyPackage(Contents);
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	const FEntityMetaDataId A = Store.FindEntity(FSoftObjectPath(APath));
	const FEntityMetaDataId B = Store.FindEntity(FSoftObjectPath(BPath));
	UTEST_TRUE("A and A.B are in the store, A.B under A", A.IsSet() && B.IsSet() && Store.GetParent(B) == A);
	FEntityMetaDataComposedRecord* ARecord = const_cast<FEntityMetaDataComposedRecord*>(Store.FindComposedRecord(A));
	FEntityMetaDataComposedRecord* BRecord = const_cast<FEntityMetaDataComposedRecord*>(Store.FindComposedRecord(B));
	UTEST_NOT_NULL("A has a composed record", ARecord);
	UTEST_NOT_NULL("A.B has a composed record", BRecord);

	UClass* TransformClass = verse::transform_component::StaticClass();
	FEntityMetaDataComposedComponent& WithoutValues = ARecord->Components.Add(TEXT("transform_component"));
	WithoutValues.ClassPath = FTopLevelAssetPath(TransformClass);
	WithoutValues.Class = TransformClass;
	FEntityMetaDataComposedComponent& WithValues = BRecord->Components.Add(TEXT("transform_component"));
	WithValues.ClassPath = FTopLevelAssetPath(TransformClass);
	WithValues.Class = TransformClass;
	WithValues.Header.Emplace();
	const UScriptStruct* PayloadStruct = Generated::GetPayloadStruct(*TransformClass, *WithValues.Header);
	UTEST_NOT_NULL("The transform component has a payload struct", PayloadStruct);
	WithValues.Payload.InitializeAs(PayloadStruct);
	FEntityMetaDataTransformComponentValues BValues;
	UTEST_TRUE("A.B's transform builds from its values", Read::BuildTransformComponentValues(*BRecord, BValues));

	// Read through the nodes of the store's resolved entity tree, made once the composed records hold what compose gives
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	FEntityMetaDataTransformComponentValues AValues;
	const Read::FReadResult ALocal = Read::ReadComponentValues(*Tree, Tree->FindByStoreEntity(A), AValues);
	TestTrue(*FString::Printf(TEXT("A's transform, present without values, is Unavailable (status %d)"), int32(ALocal.Status)), ALocal.Status == Read::EReadStatus::Unavailable);
	FEntityMetaDataTransformComponentValues BLocalValues;
	const Read::FReadResult BLocal = Read::ReadComponentValues(*Tree, Tree->FindByStoreEntity(B), BLocalValues);
	TestTrue(*FString::Printf(TEXT("A.B's own transform is Valid (status %d)"), int32(BLocal.Status)), BLocal.Status == Read::EReadStatus::Valid);
	FTransform BWorld;
	const Read::FReadResult World = Read::BuildWorldTransform(*Tree, Tree->FindByStoreEntity(B), BWorld);
	TestTrue(*FString::Printf(TEXT("A.B's world transform, under A's unknown transform, is Unavailable (status %d)"), int32(World.Status)), World.Status == Read::EReadStatus::Unavailable);
	return true;
}

/**
 * A mesh component that compose kept without values (its bytes could not be decoded, or its class's defaults could not be read) has
 * unknown materials: the materials reader answers Unavailable, rather than a mesh read as having no material slots.
 *
 * The store holds a map's entity A with a saved record; its composed record is then given what compose gives: a mesh component with neither
 * header nor payload.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataMeshMaterialsWithoutValuesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Composed.MeshMaterialsWithoutValues", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataMeshMaterialsWithoutValuesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	static const TCHAR* const MapPackage = TEXT("/Temp/EntityMetaDataMeshMaterialsWithoutValues");
	static const TCHAR* const APath = TEXT("/Temp/EntityMetaDataMeshMaterialsWithoutValues.EntityMetaDataMeshMaterialsWithoutValues:PersistentLevel.LevelEntity.A");

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseEngineAssets"), TEXT("the test, built on its cube mesh component,")))
	{
		return true;
	}
	UClass* MeshClass = LoadObject<UClass>(nullptr, TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cube"));
	UTEST_NOT_NULL("The cube mesh component class (VerseEngineAssets)", MeshClass);
	const UE::EntityMetaData::Tests::Utils::FScopedMetaDataEnabled MetaDataEnabled;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The class metadata, which compose needs", ClassMetaData);
	FEntityMetaDataStore Store;
	FPackageContents Contents;
	Contents.PackageName = FName(MapPackage);
	FPackageEntity& Entity = Contents.Entities.AddDefaulted_GetRef();
	Entity.Path = FSoftObjectPath(APath);
	Entity.Metadata.AddDefaulted_GetRef().Value = FInstancedStruct::Make(FEntityMetaDataSavedRecord());
	Store.ApplyPackage(Contents);
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	const FEntityMetaDataId A = Store.FindEntity(FSoftObjectPath(APath));
	UTEST_TRUE("A is in the store", A.IsSet());
	FEntityMetaDataComposedRecord* ARecord = const_cast<FEntityMetaDataComposedRecord*>(Store.FindComposedRecord(A));
	UTEST_NOT_NULL("A has a composed record", ARecord);
	FEntityMetaDataComposedComponent& WithoutValues = ARecord->Components.Add(TEXT("cube_mesh"));
	WithoutValues.ClassPath = FTopLevelAssetPath(MeshClass);
	WithoutValues.Class = MeshClass;

	// Read through A's node of the store's resolved entity tree, made once A's composed record holds what compose gives
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	FEntityMetaDataMeshComponentMaterials Materials;
	const Read::FReadResult Result = Read::ReadComponentValues(*Tree, Tree->FindByStoreEntity(A), Materials);
	TestTrue(*FString::Printf(TEXT("A's mesh materials, the mesh present without values, are Unavailable (status %d)"), int32(Result.Status)), Result.Status == Read::EReadStatus::Unavailable);
	TestTrue(TEXT("Unavailable: no stale entry and no slot"), !Result.HasStaleEntries() && Materials.Slots.IsEmpty());
	return true;
}

namespace UE::EntityMetaData::Tests::ComposedRecord
{

/** Checks that InResult's status is InExpected, naming the check InWhat and showing the status read. */
static void TestReadStatus(FAutomationTestBase& InTest, const FString& InWhat, const UE::EntityMetaData::Read::FReadResult& InResult, UE::EntityMetaData::Read::EReadStatus InExpected)
{
	InTest.TestEqual(*FString::Printf(TEXT("%s (issues %s)"), *InWhat, *LexToString(InResult.Issues)), FString(UE::EntityMetaData::Read::LexToString(InResult.Status)), FString(UE::EntityMetaData::Read::LexToString(InExpected)));
}

/**
 * Checks that every chain-form reader of InEntityChain answers InExpected: the entity's read result, the transform values, the mesh asset,
 * the component classes and the resolved children; the mesh asset answers InExpectedMesh instead when it is set (an entity without a mesh
 * component reads its mesh asset NotPresent where its other readers read Valid). InLabel starts each check's name.
 */
static void TestEveryReader(FAutomationTestBase& InTest, const FString& InLabel, const UE::EntityMetaData::Compose::Private::FPrefabInheritanceChain& InEntityChain, UEntityClassMetaData* InClassMetaData, UE::EntityMetaData::Read::EReadStatus InExpected, TOptional<UE::EntityMetaData::Read::EReadStatus> InExpectedMesh = {})
{
	using namespace UE::EntityMetaData;
	TestReadStatus(InTest, InLabel + TEXT(": the entity's read result"), Read::Private::GetEntityReadResult(InEntityChain, InClassMetaData), InExpected);
	FEntityMetaDataTransformComponentValues Transform;
	TestReadStatus(InTest, InLabel + TEXT(": the transform values (ReadComponentValues)"), Read::ReadComponentValues(InEntityChain, InClassMetaData, Transform), InExpected);
	FSoftObjectPath MeshAsset;
	TestReadStatus(InTest, InLabel + TEXT(": the mesh asset (GetMeshAssetPath)"), Read::GetMeshAssetPath(InEntityChain, InClassMetaData, MeshAsset), InExpectedMesh.Get(InExpected));
	TArray<TPair<FName, FTopLevelAssetPath>> Classes;
	TestReadStatus(InTest, InLabel + TEXT(": the component classes (GetComponentClasses)"), Read::GetComponentClasses(InEntityChain, InClassMetaData, Classes), InExpected);
	TArray<Compose::Private::FPrefabInheritanceChain> Children;
	TestReadStatus(InTest, InLabel + TEXT(": the resolved children (ReadResolvedChildren)"), Read::ReadResolvedChildren(InEntityChain, InClassMetaData, Children), InExpected);
}

} // namespace UE::EntityMetaData::Tests::ComposedRecord

/**
 * A record read and not composed yet (its store applied a package and was not composed since) reads Unavailable: what composing would fold
 * onto the record is not known yet, so neither Valid nor NotPresent may be answered. The store holds Truck_1 and its child Truck_1.Cab, each
 * applied with an empty record of its own, both dirty for composing:
 *   - every reader of Truck_1 and of Truck_1.Cab (the entity's read result, the transform values, the mesh asset, the component classes, the
 *     resolved children) answers Unavailable, with no ensure;
 *   - composed, then Truck_1 flagged ClassMissing and Truck_1.Cab TemplateChildMissing (issues a compose gives): Truck_1's readers answer
 *     NotPresent; then both marked dirty again (as a new package of theirs would): every reader answers Unavailable, not NotPresent, as the
 *     issues are the ones of the previous compose;
 *   - composed again, then only Truck_1.Cab marked dirty: Truck_1 reads its component classes Valid, but its resolved children Unavailable,
 *     as whether Truck_1.Cab is listed depends on its compose; once composed, Valid;
 *   - an entity only a template has (Cab, the child of P_Truck's template, under Truck_2, an instance of P_Truck saved without a record of
 *     its own, in a second store that also holds Lamp_1 with a record): its readers answer Valid once the store is composed, Unavailable
 *     while Lamp_1 is dirty (its issues follow its stored ancestors', which the store's compose may change), and Valid again once composed.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataUncomposedRecordReadTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Composed.UncomposedRecordReadsUnavailable", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataUncomposedRecordReadTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::ComposedRecord;

	// Flagged ClassMissing, Truck_1 is reported not usable (its child's TemplateChildMissing is logged at Verbose)
	AddExpectedMessagePlain(TEXT("is not usable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	const UE::EntityMetaData::Tests::Utils::FScopedMetaDataEnabled MetaDataEnabled;
	const FSoftObjectPath TruckPath(TEXT("/Temp/EntityMetaDataUncomposedRecord.EntityMetaDataUncomposedRecord:PersistentLevel.Truck_1"));
	const FSoftObjectPath CabPath(TEXT("/Temp/EntityMetaDataUncomposedRecord.EntityMetaDataUncomposedRecord:PersistentLevel.Truck_1.Cab"));
	FPackageContents Contents;
	Contents.PackageName = FName(TEXT("/Temp/EntityMetaDataUncomposedRecord"));
	for (const FSoftObjectPath& Path : { TruckPath, CabPath })
	{
		FPackageEntity& Entity = Contents.Entities.AddDefaulted_GetRef();
		Entity.Path = Path;
		Entity.Metadata.AddDefaulted_GetRef().Value = FInstancedStruct::Make(FEntityMetaDataSavedRecord());
	}
	FEntityMetaDataStore Store;
	Store.ApplyPackage(Contents);
	const FEntityMetaDataId TruckId = Store.FindEntity(TruckPath);
	const FEntityMetaDataId CabId = Store.FindEntity(CabPath);
	UTEST_TRUE("Truck_1 and Truck_1.Cab are in the store, Truck_1.Cab under Truck_1", Store.IsValid(TruckId) && Store.IsValid(CabId) && Store.GetParent(CabId) == TruckId);
	UTEST_TRUE("Truck_1 and Truck_1.Cab are dirty for composing", Store.IsComposeDirty(TruckId) && Store.IsComposeDirty(CabId));
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The class metadata, which compose needs", ClassMetaData);
	const Read::FReadResult Result = Read::Private::GetEntityReadResult(Compose::Private::MakeInheritanceChain(Store, TruckId, ClassMetaData), ClassMetaData);
	TestEqual(TEXT("A record not composed yet reads Unavailable"), FString(Read::LexToString(Result.Status)), FString(Read::LexToString(Read::EReadStatus::Unavailable)));
	TestEveryReader(*this, TEXT("Not composed yet, Truck_1"), Compose::Private::MakeInheritanceChain(Store, TruckId, ClassMetaData), ClassMetaData, Read::EReadStatus::Unavailable);
	TestEveryReader(*this, TEXT("Not composed yet, Truck_1.Cab"), Compose::Private::MakeInheritanceChain(Store, CabId, ClassMetaData), ClassMetaData, Read::EReadStatus::Unavailable);

	// Composed: the readers read the records
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	UTEST_EQUAL("Composed: nothing is dirty", Store.NumComposeDirty(), 0);
	TArray<TPair<FName, FTopLevelAssetPath>> Classes;
	TestReadStatus(*this, TEXT("Composed: Truck_1's component classes"), Read::GetComponentClasses(Compose::Private::MakeInheritanceChain(Store, TruckId, ClassMetaData), ClassMetaData, Classes), Read::EReadStatus::Valid);

	// The issues a compose gives an entity loading does not create, then a change not composed yet: the issues are the previous compose's
	Store.AddEntityIssue(TruckId, EIssue::ClassMissing);
	Store.AddEntityIssue(CabId, EIssue::TemplateChildMissing);
	TestReadStatus(*this, TEXT("Composed with ClassMissing: Truck_1's component classes"), Read::GetComponentClasses(Compose::Private::MakeInheritanceChain(Store, TruckId, ClassMetaData), ClassMetaData, Classes), Read::EReadStatus::NotPresent);
	Store.MarkUpdated({ TruckId });
	UTEST_TRUE("Marked updated: Truck_1 and Truck_1.Cab are dirty for composing", Store.IsComposeDirty(TruckId) && Store.IsComposeDirty(CabId));
	TestEveryReader(*this, TEXT("Dirty after a compose that gave ClassMissing, Truck_1"), Compose::Private::MakeInheritanceChain(Store, TruckId, ClassMetaData), ClassMetaData, Read::EReadStatus::Unavailable);
	TestEveryReader(*this, TEXT("Dirty after a compose that gave TemplateChildMissing, Truck_1.Cab"), Compose::Private::MakeInheritanceChain(Store, CabId, ClassMetaData), ClassMetaData, Read::EReadStatus::Unavailable);

	// Composed again (compose decides its issues afresh), then only the child marked dirty
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	UTEST_FALSE("Composed again: Truck_1 is no longer ClassMissing", EnumHasAnyFlags(Store.GetEntityIssues(TruckId), EIssue::ClassMissing));
	Store.MarkUpdated({ CabId });
	UTEST_TRUE("Truck_1.Cab marked updated: Truck_1.Cab is dirty, Truck_1 is not", Store.IsComposeDirty(CabId) && !Store.IsComposeDirty(TruckId));
	{
		const Compose::Private::FPrefabInheritanceChain TruckChain = Compose::Private::MakeInheritanceChain(Store, TruckId, ClassMetaData);
		TestReadStatus(*this, TEXT("A clean parent of a dirty child: its component classes"), Read::GetComponentClasses(TruckChain, ClassMetaData, Classes), Read::EReadStatus::Valid);
		TArray<Compose::Private::FPrefabInheritanceChain> Children;
		TestReadStatus(*this, TEXT("A clean parent of a dirty child: its resolved children"), Read::ReadResolvedChildren(TruckChain, ClassMetaData, Children), Read::EReadStatus::Unavailable);
	}
	Compose::ComposeDirtyEntities(ClassMetaData, Store);
	{
		TArray<Compose::Private::FPrefabInheritanceChain> Children;
		TestReadStatus(*this, TEXT("The child composed: the parent's resolved children"), Read::ReadResolvedChildren(Compose::Private::MakeInheritanceChain(Store, TruckId, ClassMetaData), ClassMetaData, Children), Read::EReadStatus::Valid);
		TestEqual(TEXT("The child composed: Truck_1.Cab is the parent's one resolved child"), Children.Num(), 1);
	}

	// A template-only entity: P_Truck, whose template root TruckRoot has a child Cab, saved
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("UncomposedTemplateOnly"));
	const FString Folder = TestContent.GetPackagePath();
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_NOT_NULL("A blank map was created", World);
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* TruckRoot = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(TEXT("TruckRoot")));
	UTEST_NOT_NULL("TruckRoot was created", TruckRoot);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(TruckRoot);
	verse::entity* Cab = UE::SceneGraphAPI::CreateEntity(TruckRoot, verse::entity::StaticClass(), FName(TEXT("Cab")));
	UTEST_NOT_NULL("Cab was created", Cab);
	UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Cab);
	UEntityPrefab* TruckPrefab = UE::SceneGraphUtil::CreateEmptyPrefab(TEXT("P_Truck"), Folder / TEXT("P_Truck"));
	UTEST_NOT_NULL("P_Truck was created empty", TruckPrefab);
	UTEST_NOT_NULL("P_Truck was made from TruckRoot", UE::SceneGraphUtil::CreatePrefabFromEntity(TruckRoot, TruckPrefab));
	UTEST_TRUE("P_Truck was saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*TruckPrefab));
	const verse::entity* TruckTemplate = TruckPrefab->GeneratedClass->GetDefaultObject<verse::entity>();
	UTEST_NOT_NULL("P_Truck has a template", TruckTemplate);
	UTEST_TRUE("P_Truck's template holds Cab", TruckTemplate->GetEntities().Num() == 1);
	const FName TemplateCabName = TruckTemplate->GetEntities()[0]->GetFName();

	// A store holding Truck_2, an instance of P_Truck without a record (its Cab is template-only), and Lamp_1, with a record
	FPackageContents TemplateOnlyContents;
	TemplateOnlyContents.PackageName = FName(*(Folder / TEXT("UncomposedTemplateOnly_Map")));
	const FSoftObjectPath Truck2Path(FString::Printf(TEXT("%s.UncomposedTemplateOnly_Map:PersistentLevel.LevelRoot.Truck_2"), *TemplateOnlyContents.PackageName.ToString()));
	const FSoftObjectPath LampPath(FString::Printf(TEXT("%s.UncomposedTemplateOnly_Map:PersistentLevel.LevelRoot.Lamp_1"), *TemplateOnlyContents.PackageName.ToString()));
	FPackageEntity& Truck2 = TemplateOnlyContents.Entities.AddDefaulted_GetRef();
	Truck2.Path = Truck2Path;
	Truck2.ClassPath = FTopLevelAssetPath(TruckPrefab->GeneratedClass.Get());
	FPackageEntity& Lamp = TemplateOnlyContents.Entities.AddDefaulted_GetRef();
	Lamp.Path = LampPath;
	Lamp.Metadata.AddDefaulted_GetRef().Value = FInstancedStruct::Make(FEntityMetaDataSavedRecord());
	FEntityMetaDataStore TemplateOnlyStore;
	TemplateOnlyStore.ApplyPackage(TemplateOnlyContents);
	Compose::ComposeDirtyEntities(ClassMetaData, TemplateOnlyStore);
	const FEntityMetaDataId Truck2Id = TemplateOnlyStore.FindEntity(Truck2Path);
	const FEntityMetaDataId LampId = TemplateOnlyStore.FindEntity(LampPath);
	UTEST_TRUE("Truck_2 and Lamp_1 are in the store", Truck2Id.IsSet() && LampId.IsSet());
	TArray<Compose::Private::FPrefabInheritanceChain> TruckChildren;
	const Read::FReadResult TruckChildrenRead = Read::ReadResolvedChildren(Compose::Private::MakeInheritanceChain(TemplateOnlyStore, Truck2Id, ClassMetaData), ClassMetaData, TruckChildren);
	UTEST_TRUE(*FString::Printf(TEXT("Composed: Truck_2's resolved children are read (status %s)"), Read::LexToString(TruckChildrenRead.Status)), TruckChildrenRead.Status == Read::EReadStatus::Valid);
	UTEST_EQUAL("Composed: Truck_2 has one resolved child", TruckChildren.Num(), 1);
	UTEST_FALSE("Truck_2's child is template-only: the store does not hold it", TruckChildren[0].HasStoreEntity());
	TestEqual(TEXT("Truck_2's template-only child is Cab"), TruckChildren[0].Name, TemplateCabName);
	// Cab's chain, made afresh for each read as the node readers make it: GetResolvedChildren lists the children without the readers' checks
	auto MakeCabChain = [&TemplateOnlyStore, Truck2Id, ClassMetaData]() -> TOptional<Compose::Private::FPrefabInheritanceChain>
	{
		TArray<Compose::Private::FPrefabInheritanceChain> Children;
		Read::GetResolvedChildren(Compose::Private::MakeInheritanceChain(TemplateOnlyStore, Truck2Id, ClassMetaData), ClassMetaData, Children);
		return Children.Num() == 1 ? TOptional<Compose::Private::FPrefabInheritanceChain>(Children[0]) : TOptional<Compose::Private::FPrefabInheritanceChain>();
	};
	TOptional<Compose::Private::FPrefabInheritanceChain> CabChain = MakeCabChain();
	UTEST_TRUE("Composed: Truck_2 lists one child, Cab", CabChain.IsSet());
	TestEveryReader(*this, TEXT("Composed, template-only Cab"), *CabChain, ClassMetaData, Read::EReadStatus::Valid, Read::EReadStatus::NotPresent);

	TemplateOnlyStore.MarkUpdated({ LampId });
	UTEST_TRUE("Lamp_1 marked updated: Lamp_1 is dirty, Truck_2 is not", TemplateOnlyStore.IsComposeDirty(LampId) && !TemplateOnlyStore.IsComposeDirty(Truck2Id));
	CabChain = MakeCabChain();
	UTEST_TRUE("Another entity of the store dirty: Truck_2 lists one child, Cab", CabChain.IsSet());
	TestEveryReader(*this, TEXT("Another entity of the store dirty, template-only Cab"), *CabChain, ClassMetaData, Read::EReadStatus::Unavailable);

	Compose::ComposeDirtyEntities(ClassMetaData, TemplateOnlyStore);
	CabChain = MakeCabChain();
	UTEST_TRUE("The store composed again: Truck_2 lists one child, Cab", CabChain.IsSet());
	TestEveryReader(*this, TEXT("The store composed again, template-only Cab"), *CabChain, ClassMetaData, Read::EReadStatus::Valid, Read::EReadStatus::NotPresent);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
