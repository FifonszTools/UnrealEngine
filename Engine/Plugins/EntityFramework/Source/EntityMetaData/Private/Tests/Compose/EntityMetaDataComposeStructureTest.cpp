// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"
#include "Tests/EntityMetaDataGeneratedTestTypes.h"
#include "UObject/PackageStructuredMetadata.h"

// Outside the tests' guard: the class is registered wherever its header is compiled, which includes targets that compile the automation
// tests without the automation worker (the content worker)
#if WITH_EDITORONLY_DATA
void UEntityMetaDataTestSectionPayloadSource::GetPackageStructuredMetadata(FPackageStructuredMetadataContext& InOutSaveContext)
{
	Super::GetPackageStructuredMetadata(InOutSaveContext);
	FEntityMetaDataTestSectionPayload Payload;
	Payload.Value = 1;
	InOutSaveContext.Add(Payload);
}
#endif

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Component.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "Read/EntityMetaDataResolvedEntityTreePrivate.h"
#include "EntityMetaDataStore.h"
#include "Tests/EntityMetaDataGymReadersTest.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "Read/EntityMetaDataNodeReadersPrivate.h"
#include "EntityPrefab.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "MeshEntityComponent.h"
#include "Misc/PackageName.h"
#include "Misc/StringBuilder.h"
#include "SceneGraphUtil.h"
#include "TransformEntityComponent.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "AssetRegistry/PackageReader.h"
#include "Tests/EntityMetaDataGeneratedTestTypes.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "Read/EntityMetaDataReaders.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "HAL/FileManager.h"
#include "MetaData/MeshComponentMetaData.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/SecureHash.h"
#include "UObject/Linker.h"
#include "UObject/PackageFileSummary.h"
#include "AssetRegistry/PackageStructuredMetadataReader.h"
#include "UObject/PackageStructuredMetadata.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"
#include "HAL/IConsoleManager.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "UObject/CoreRedirects.h"
#include "UObject/UObjectIterator.h"

namespace UE::EntityMetaData::Tests::Structure
{

/** Declared in this namespace so the test bodies' using-directive picks it up along with everything else here. */
namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;


/** A list of names as one readable string, for a failure that has to say which names diverged rather than how many. */
static FString DescribeNames(TConstArrayView<FName> InNames)
{
	TStringBuilder<256> Out;
	for (const FName Name : InNames)
	{
		if (Out.Len() > 0)
		{
			Out << TEXT(", ");
		}
		Out << Name;
	}

	return Out.Len() > 0 ? FString(Out.ToString()) : FString(TEXT("<none>"));
}

/**
 * What each side has that the other does not, counted rather than merely present.
 *
 * Counted because the two sides are compared by base name, and a base name is not unique on its own -- a parent with
 * two children of the same readable part would otherwise hide one of them going missing behind the other still being
 * there. Removing one occurrence per match leaves exactly the entries that have no partner.
 */
static void DiffNames(TConstArrayView<FName> InLeft, TConstArrayView<FName> InRight, TArray<FName>& OutOnlyLeft, TArray<FName>& OutOnlyRight)
{
	OutOnlyLeft.Reset();
	OutOnlyLeft.Append(InLeft.GetData(), InLeft.Num());
	OutOnlyRight.Reset();

	for (const FName Name : InRight)
	{
		if (OutOnlyLeft.RemoveSingle(Name) == 0)
		{
			OutOnlyRight.Add(Name);
		}
	}
}

/** Base names of an entity's live children, which is the side of every comparison here that is not in question. */
static void GetLiveChildBaseNames(const verse::entity* InEntity, TArray<FName>& OutNames)
{
	OutNames.Reset();
	for (TNonNullPtr<verse::entity> Child : InEntity->GetEntities())
	{
		OutNames.Add(GymLookup::BaseNameOf(Child->GetFName()));
	}
}

/**
 * Whether the live entity has a child of this exact name.
 *
 * By whole name rather than base name, unlike every comparison of two lists here: the names being asked about come out
 * of a removal record, which states the name one level of the chain deleted, and the whole point of the question is
 * whether the entity in front of us is that same subobject.
 */
static bool HasLiveChildNamed(const verse::entity* InEntity, FName InExactName)
{
	for (TNonNullPtr<verse::entity> Child : InEntity->GetEntities())
	{
		if (Child->GetFName() == InExactName)
		{
			return true;
		}
	}

	return false;
}

/** The same for a component, which a removal record names the same way. */
static bool HasLiveComponentNamed(const verse::entity* InEntity, FName InExactName)
{
	for (TNonNullPtr<verse::component> Component : InEntity->GetComponents())
	{
		if (Component->GetFName() == InExactName)
		{
			return true;
		}
	}

	return false;
}

/** Whether the resolved child list holds a child of this exact name. */
static bool ResolvesChildNamed(TConstArrayView<FName> InChildNames, FName InExactName)
{
	for (const FName ChildName : InChildNames)
	{
		if (ChildName == InExactName)
		{
			return true;
		}
	}

	return false;
}

/** Enough levels for any prefab chain the gym builds, and a stop for a cycle rather than a hang. */
static constexpr int32 MaxTemplateChainDepth = 16;

/**
 * Every template entity an entity inherits from (its archetype chain), nearest first: its archetype, that archetype's archetype, and so on.
 *
 * One level is not enough, which is the whole reason this is a chain. A prefab derived from another prefab records what
 * it removed relative to *its* base, so a subobject it deleted is already absent from the nearest template -- the only
 * level that still has it is the one that authored it, further along the chain. Checking one level would therefore say nothing about
 * exactly the removals that are hardest to get right.
 *
 * An entity authored in the map itself has the bare entity class default object as its archetype, which has no children
 * and no components, so it contributes nothing and the comparison it takes part in is vacuous rather than wrong.
 */
static void GetTemplateChain(const verse::entity* InEntity, TArray<verse::entity*>& OutTemplates)
{
	OutTemplates.Reset();

	const UObject* Current = InEntity;
	for (int32 Depth = 0; Depth < MaxTemplateChainDepth; ++Depth)
	{
		UObject* Template = Current->GetArchetype();
		verse::entity* TemplateEntity = Template != Current ? Cast<verse::entity>(Template) : nullptr;
		if (TemplateEntity == nullptr)
		{
			return;
		}

		OutTemplates.Add(TemplateEntity);
		Current = Template;
	}
}

/** The class default object of a prefab, fetched afresh because every compile builds a new one. */
static verse::entity* GetPrefabTemplate(UEntityPrefab& InPrefab)
{
	UClass* GeneratedClass = InPrefab.GeneratedClass.Get();
	return GeneratedClass != nullptr ? GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

/**
 * Adds a child with a transform and a mesh to a prefab's template, then compiles and saves.
 *
 * The name is decided by the creation path, which appends a universally unique suffix to the prefix it is given, so it
 * comes back in OutName rather than being chosen by the caller. Compiled because a structural edit reaches the
 * generated class through the override system and the compile is where it either takes or is lost.
 */
static bool AddChildToTemplateAndSave(FName InNamePrefix, const FVector& InLocalOffset, UEntityPrefab& InOutPrefab, FName& OutName)
{
	verse::entity* Template = GetPrefabTemplate(InOutPrefab);
	if (Template == nullptr)
	{
		return false;
	}

	verse::entity* Child = UE::SceneGraphAPI::CreateEntity(Template, verse::entity::StaticClass(), InNamePrefix);
	if (Child == nullptr)
	{
		return false;
	}

	OutName = Child->GetFName();

	if (verse::transform_component* Transform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Child))
	{
		Transform->SetLocalFTransform(FTransform(InLocalOffset));
	}

	// A mesh as well as a transform, so the child has more than one component in its record and a value resolved from
	// nowhere has somewhere to show up besides the transform.
	if (UClass* ShapeClass = LoadClass<verse::mesh_component>(nullptr, TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cone")))
	{
		UE::SceneGraphAPI::CreateComponent(Child, ShapeClass);
	}

	FKismetEditorUtilities::CompileBlueprint(&InOutPrefab, EBlueprintCompileOptions::SkipSave);
	return SavePrefab(InOutPrefab);
}

} // namespace UE::EntityMetaData::Tests::Structure

/**
 * The resolved tree describes the same hierarchy the loaded entities are, entity for entity.
 *
 * Every other gym test asks what a record's fields say. This one asks about the shape: which entities exist, which
 * components they have, and what the metadata claims went away. Those are the answers a reader acts on before it ever
 * looks at a value -- an entity the resolution invents is drawn and is not there, and one it drops is there and is not
 * drawn -- and they are the answers no comparison of values can catch, because an entity that is never enumerated is
 * never compared either.
 *
 * The ground truth is the live entities of the loaded map, which is the strongest one available: the runtime built them
 * from the same packages, through the loader rather than through anything this system wrote. Stated as invariants over
 * the whole map rather than as expectations per case, so a combination added to the gym is covered by it without a
 * matching change here.
 *
 * Three things are checked of every entity in the map:
 *
 * - **The child set.** The node's children in the resolved entity tree have to name exactly the children the live entity has. Compared by base name,
 *   because the suffix on a gym name is different every time the content is rebuilt, and counted rather than by
 *   membership so that two children of the same readable part cannot cover for each other. Both directions of the
 *   difference are reported by name, since "resolved 12, live 11" is not something anyone can act on.
 * - **The removal set.** What the chain says was removed is checked against what is actually absent. Both directions
 *   again, and they are not symmetric: a name the union reports and the entity still has is only legitimate if a nearer
 *   level re-added it, which enumeration must then also say; and a subobject any level of its class chain has and the
 *   entity does not must be in the union, or the write lost a removal. The whole chain rather than the nearest
 *   template, because a derived prefab's removal leaves the subobject absent from the nearest level already.
 * - **The resolved path.** It has to be the live entity's own path rather than merely something that resolves to it,
 *   because a consumer that cannot key on a record index keys on this.
 *
 * Runs against the packages on disk of the gym generated in the test's own folder (PrepareGym).
 */
bool FEntityMetaDataGymReadersTestBase::CheckResolvedStructureMatchesLiveTree(const FGym& Gym)
{
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::Structure;

	const FString& MapFilename = Gym.MapFilename;

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);

	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The gym map loaded", World);

	const UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available to resolve against", ClassMetaData);

	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	UTEST_TRUE("The store holds the gym's entities", Store.Num() > 0);

	int32 Visited = 0;
	int32 ComparedChildSets = 0;
	int32 ComparedAgainstTemplates = 0;
	int32 TemplateOnlyEntities = 0;
	int32 RemovalsCrossChecked = 0;

	TArray<FName> ResolvedChildren;
	TArray<FName> ResolvedNames;
	TArray<FName> LiveNames;
	TArray<FName> OnlyResolved;
	TArray<FName> OnlyLive;
	TArray<verse::entity*> Templates;
	TArray<FName> TemplateChildNames;
	TArray<FName> TemplateComponentNames;
	Read::Private::FComposedRemovedSubObjects Removed;

	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32)
	{
		++Visited;
		if (!Tree->HasStoreEntity(Entity))
		{
			++TemplateOnlyEntities;
		}

		const FSoftObjectPath ResolvedPath = Tree->GetPath(Entity);
		const FString PathText = ResolvedPath.ToString();

		verse::entity* Live = Cast<verse::entity>(ResolvedPath.ResolveObject());
		if (Live == nullptr)
		{
			AddError(FString::Printf(TEXT("'%s' is in the resolved tree but no such entity is loaded."), *PathText));
			return;
		}

		if (Live->GetPathName() != PathText)
		{
			AddError(FString::Printf(TEXT("'%s' resolves to the entity at '%s', which is a different path."), *PathText, *Live->GetPathName()));
		}

		ResolvedChildren.Reset();
		Tree->ForEachChild(Entity, [&Tree, &ResolvedChildren](Read::FResolvedEntityId Child)
		{
			ResolvedChildren.Add(Tree->GetName(Child));
		});

		ResolvedNames.Reset();
		for (const FName ChildName : ResolvedChildren)
		{
			ResolvedNames.Add(GymLookup::BaseNameOf(ChildName));
		}

		GetLiveChildBaseNames(Live, LiveNames);
		DiffNames(ResolvedNames, LiveNames, OnlyResolved, OnlyLive);
		if (!OnlyResolved.IsEmpty() || !OnlyLive.IsEmpty())
		{
			AddError(FString::Printf(TEXT("'%s' resolves a child set the entity does not have.\n  resolved but not there: %s\n  there but not resolved: %s"), *PathText, *DescribeNames(OnlyResolved), *DescribeNames(OnlyLive)));
		}

		++ComparedChildSets;

		Read::Private::GetComposedRemovedSubObjects(*Tree, Entity, Removed);

		// A name the union reports is normally simply gone. The exception is the one shape the union deliberately
		// cannot express: a middle level removed the child and a nearer one brought it back under the same name, so the
		// entity has it after all. Enumeration is what is supposed to know the difference, so that is what is asked.
		for (const FName RemovedName : Removed.EntityNames)
		{
			if (HasLiveChildNamed(Live, RemovedName) && !ResolvesChildNamed(ResolvedChildren, RemovedName))
			{
				AddError(FString::Printf(TEXT("'%s' still has the child '%s' that a level removed, and resolution does not enumerate it."), *PathText, *RemovedName.ToString()));
			}
		}

		// The other direction, against every template the entity inherits from: a subobject some level has and the
		// entity does not is a removal, and it has to have been recorded. Nothing else in the metadata states it --
		// absence on its own means "inherited" -- so a removal that went missing here is a subobject a reader would
		// draw forever, with the payloads of the level that authored it.
		GetTemplateChain(Live, Templates);

		TemplateChildNames.Reset();
		TemplateComponentNames.Reset();
		for (verse::entity* Template : Templates)
		{
			for (TNonNullPtr<verse::entity> TemplateChild : Template->GetEntities())
			{
				TemplateChildNames.AddUnique(TemplateChild->GetFName());
			}

			for (TNonNullPtr<verse::component> TemplateComponent : Template->GetComponents())
			{
				TemplateComponentNames.AddUnique(TemplateComponent->GetFName());
			}
		}

		if (TemplateChildNames.IsEmpty() && TemplateComponentNames.IsEmpty())
		{
			return;
		}

		++ComparedAgainstTemplates;

		for (const FName Name : TemplateChildNames)
		{
			if (!HasLiveChildNamed(Live, Name))
			{
				++RemovalsCrossChecked;
				if (!Removed.EntityNames.Contains(Name))
				{
					AddError(FString::Printf(TEXT("'%s' does not have the child '%s' that a level of its class chain authored, and no removal record says so."), *PathText, *Name.ToString()));
				}
			}
		}

		for (const FName Name : TemplateComponentNames)
		{
			if (!HasLiveComponentNamed(Live, Name))
			{
				++RemovalsCrossChecked;
				if (!Removed.ComponentNames.Contains(Name))
				{
					AddError(FString::Printf(TEXT("'%s' does not have the component '%s' that a level of its class chain authored, and no removal record says so."), *PathText, *Name.ToString()));
				}
			}
		}
	});

	// Said out loud because every assertion above is of the form "these two agree", and two empty sets agree. The
	// counts are what distinguishes a run that checked the gym from one that walked past it.
	AddInfo(FString::Printf(TEXT("Walked %d resolved entities, %d of them template-only; compared %d child sets and %d against a template, cross-checking %d absent subobjects."), Visited, TemplateOnlyEntities, ComparedChildSets, ComparedAgainstTemplates, RemovalsCrossChecked));

	UTEST_TRUE("The walk reached the gym's entities", Visited >= Store.Num());
	UTEST_TRUE("Child sets were actually compared", ComparedChildSets > 0);
	UTEST_TRUE("Entities were compared against a template that has something to compare", ComparedAgainstTemplates > 0);
	UTEST_TRUE("The gym holds entities that removed a subobject, so the removal check had something to check", RemovalsCrossChecked > 0);

	return true;
}

/**
 * An entity only a class template has resolves like one that wrote its own values, and is where the live one is.
 *
 * A template-only entity is the case a store cannot answer for on its own: the record tree is built from the exports a
 * package holds, so a child a prefab gained after a map was last saved has no record in that map's store, and yet
 * loading the map instantiates it from the class default object. It has no index anything can key on and it wrote
 * nothing anywhere, so every value has to come from its class chain and its identity has to be its path.
 *
 * The condition has to be made rather than found: the gym is built and saved in one pass, so every entity it places is
 * exported. Adding a child to a prefab and saving *before* the map is loaded produces it -- the map's records are the
 * records it was saved with, and the live instances are built from the template as it now is. The gym is generated in
 * the test's own folder (PrepareGym), so the edit stays there.
 *
 * Prefab_MatrixL1 is the one edited because two further levels derive from it, so one edit produces template-only
 * entities under instances one, two and three levels away from the level that authored them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataTemplateOnlyStructureTest, UE_ENTITY_METADATA_MANUAL_TESTS ".TemplateOnlyEntityMatchesLiveTree", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataTemplateOnlyStructureTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::Structure;

	// A prefix rather than a name: the creation path appends a unique suffix, so the name only exists once the child
	// does.
	static const FName GainedChildBaseName(TEXT("GainedAfterSave"));
	static const FVector GainedChildOffset(0.0, 0.0, 909.0);

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("TemplateOnlyEntityMatchesLiveTree"));
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MapFilename))
	{
		return true;
	}

	UEntityPrefab* Prefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(TestContent.GetPackagePath(), TEXT("Prefab_MatrixL1")));
	UTEST_NOT_NULL("The base of the matrix family loaded", Prefab);

	FName GainedChildName = NAME_None;
	UTEST_TRUE("A child was added to the prefab's template and the prefab saved", AddChildToTemplateAndSave(GainedChildBaseName, GainedChildOffset, *Prefab, GainedChildName));
	UTEST_EQUAL("The added child carries the base name it was authored under", GymLookup::BaseNameOf(GainedChildName), GainedChildBaseName);
	AddInfo(FString::Printf(TEXT("The child added to the template is named '%s'."), *GainedChildName.ToString()));

	// The map is loaded after the edit, which is what makes the live instances have a child the map's records do not.
	// Nothing fetched before this survives it, so nothing fetched before the load (the prefab, its template) is used after it.
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);

	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The gym map loaded", World);

	const UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available to resolve against", ClassMetaData);

	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	const int32 NumRecords = Store.Num();

	int32 TemplateOnlyEntities = 0;
	int32 GainedChildrenFound = 0;
	// The class of the instance each gained child is under: instances of Prefab_MatrixL1, L2 and L3 put it one, two and three levels
	// away from the level that authored it
	TSet<FString> GainedUnderClasses;

	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32)
	{
		if (Tree->HasStoreEntity(Entity))
		{
			return;
		}

		++TemplateOnlyEntities;

		const FSoftObjectPath ResolvedPath = Tree->GetPath(Entity);
		const FString PathText = ResolvedPath.ToString();

		// The path is a template-only entity's whole identity: it has no record index, so this is the only handle a
		// consumer can hold on to, and it is worth nothing unless it names the entity the loader built.
		verse::entity* Live = Cast<verse::entity>(ResolvedPath.ResolveObject());
		if (Live == nullptr)
		{
			AddError(FString::Printf(TEXT("'%s' is resolved from a class template but no such entity is loaded."), *PathText));
			return;
		}

		if (Live->GetPathName() != PathText)
		{
			AddError(FString::Printf(TEXT("'%s' resolves to the entity at '%s', which is a different path."), *PathText, *Live->GetPathName()));
		}

		if (GymLookup::BaseNameOf(Tree->GetName(Entity)) != GainedChildBaseName)
		{
			// Some other entity the gym's templates provide and this map never exported. Its path was checked above,
			// which is all that can be said about it without knowing what it is.
			return;
		}

		++GainedChildrenFound;
		FTopLevelAssetPath ParentClass;
		const Read::EReadStatus ParentClassStatus = Read::GetEntityClass(*Tree, Tree->GetParent(Entity), ParentClass).Status;
		if (ParentClassStatus == Read::EReadStatus::Valid || ParentClassStatus == Read::EReadStatus::Stale)
		{
			GainedUnderClasses.Add(ParentClass.GetAssetName().ToString());
		}

		if (Tree->GetName(Entity) != GainedChildName)
		{
			AddError(FString::Printf(TEXT("The template-only child is named '%s', expected the name the template gave it, '%s'."), *Tree->GetName(Entity).ToString(), *GainedChildName.ToString()));
		}

		// Values purely from the class chain, since the entity wrote nothing anywhere. Both the transform and the mesh,
		// because the transform alone would not show a component's node coming from the template.
		FTransform Transform;
		if (!UE::EntityMetaData::Tests::Utils::ResolveLocalTransform(*Tree, Entity, Transform))
		{
			AddError(FString::Printf(TEXT("'%s' resolves no transform, so nothing came from its class chain."), *PathText));
		}
		else if (!Transform.GetLocation().Equals(GainedChildOffset))
		{
			AddError(FString::Printf(TEXT("'%s' resolves %s, expected the template's %s."), *PathText, *Transform.GetLocation().ToString(), *GainedChildOffset.ToString()));
		}

		if (UE::EntityMetaData::Tests::Utils::ResolveMeshPath(*Tree, Entity).IsNull())
		{
			AddError(FString::Printf(TEXT("'%s' resolves no mesh path, so its component's values did not come from the template."), *PathText));
		}
	});

	AddInfo(FString::Printf(TEXT("The walk found %d template-only entities, %d of them the child the prefab gained."), TemplateOnlyEntities, GainedChildrenFound));

	// Without a subject every assertion in the loop is vacuous, so the absence of one is the failure rather than a
	// quiet pass. Every instance of the three matrix levels inherits the child, so there is more than one.
	UTEST_TRUE("The prefab's new child reached the map's instances without a record", GainedChildrenFound > 0);
	for (const TCHAR* PrefabClass : { TEXT("Prefab_MatrixL1_C"), TEXT("Prefab_MatrixL2_C"), TEXT("Prefab_MatrixL3_C") })
	{
		TestTrue(FString::Printf(TEXT("The new child reached an instance of %s"), PrefabClass), GainedUnderClasses.Contains(PrefabClass));
	}
	UTEST_EQUAL("Nothing was materialised into the store", Store.Num(), NumRecords);

	return true;
}

namespace UE::EntityMetaData::Tests::OrphanedOverrides
{

/** Declared in this namespace so the test body's using-directive picks it up along with everything else here. */
namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;

/**
 * The gym's instance Case16_FlaggedUntouched, an instance of the prefab Prefab_FlaggedBase that changed nothing under its own root, by
 * base name.
 *
 * Placing the instance overrode its root's transform and nothing else, so the instance's own metadata is a single override record holding
 * that transform, written as overrides only. Nothing in the payload says the record expects a base -- a record naming one value reads the
 * same whether that value was overridden or was all there was -- which is why the record says it instead (Base).
 *
 * Addressed as a chain of base names from the store's root rather than as an object path, because the gym's names carry a universally
 * unique suffix that changes every time the content is rebuilt.
 */
static const FName UntouchedInstancePath[] = { FName(TEXT("Case16_FlaggedUntouched")) };

/**
 * The child FlaggedCube of the gym's instance Case15_FlaggedPartial, another instance of Prefab_FlaggedBase. FlaggedCube overrode one
 * visualization property of its mesh component (TranslucencySortPriority 7) and inherits the rest (CastShadow off, from Prefab_FlaggedBase).
 */
static const FName PartialOverrideChildPath[] = { FName(TEXT("Case15_FlaggedPartial")), FName(TEXT("FlaggedCube")) };

/** An untouched instance of Prefab_Derived, which derives from Prefab_Base: its root's record is the placement's transform. */
static const FName DerivedUntouchedInstancePath[] = { FName(TEXT("Case11_DerivedUntouched")) };

/**
 * The child Cube of the gym's instance Case13_DerivedBaseValue, an instance of Prefab_Derived. The instance moved Cube, a value Prefab_Base
 * set and Prefab_Derived left alone.
 */
static const FName DerivedBaseValueChildPath[] = { FName(TEXT("Case13_DerivedBaseValue")), FName(TEXT("Cube")) };

/**
 * The control: the gym's instance Case01_Untouched, an instance of Prefab_Base, whose template stays readable in both tests, so the flag
 * can be shown to follow the missing template and not the map. Prefab_Base is unrelated to Prefab_FlaggedBase, and is the parent prefab
 * of Prefab_Derived, whose metadata it does not need.
 */
static const FName ControlInstancePath[] = { FName(TEXT("Case01_Untouched")) };

/**
 * The structured metadata entry one entity wrote for one metadata struct type, matched on where the object sits inside its package.
 *
 * Not a lookup by exact path (FReader::Read takes one): the recorded path leads with the asset name and every
 * name in it carries a unique suffix, so there is nothing a caller could write down to compare against. The trailing
 * base names are, and they are what identifies the entity.
 *
 * Matched against the recorded path rather than against a path taken from the store, because this runs before the map
 * is loaded: the write side of the flag is checked first so a failure there is not confused with one in the reader.
 */
static const UE::PackageStructuredMetadata::FReader::FEntryInfo* FindEntry(const UE::PackageStructuredMetadata::FReader& InMetaDataReader, TConstArrayView<FName> InEntityBaseNames, const UScriptStruct* InStruct)
{
	if (InStruct == nullptr)
	{
		return nullptr;
	}

	for (const UE::PackageStructuredMetadata::FReader::FEntryInfo& Entry : InMetaDataReader.GetEntries())
	{
		if (Entry.Struct == InStruct && GymLookup::PathEndsWithBaseNames(Entry.ObjectPath.ToString(), InEntityBaseNames))
		{
			return &Entry;
		}
	}

	return nullptr;
}

/** The file of a package, or empty when there is none. */
static FString FileOfPackage(const TCHAR* InPackageName)
{
	FString Filename;
	FPackageName::DoesPackageExist(InPackageName, &Filename);
	return Filename;
}

static FString HashOfFile(const FString& InFilename)
{
	return InFilename.IsEmpty() ? FString() : LexToString(FMD5Hash::HashFile(*InFilename));
}

/**
 * Closes the loaded package's file handle, which is what lets its file be written over.
 *
 * A package the editor read keeps a loader attached, and the loader holds the file open: deleting the file fails with a
 * sharing violation and writing over the file fails outright. The gym's other tests never meet this, because each of them
 * saves the prefab before putting its bytes back and saving is what detaches the loader. Phase 2 of the test below writes
 * over the file without saving first, so the loader is detached explicitly there, after a full load so that nothing is
 * left needing it.
 */
static void DetachLoader(const TCHAR* InPackageName)
{
	if (UPackage* Package = FindPackage(nullptr, InPackageName))
	{
		Package->FullyLoad();
		ResetLoaders(Package);
	}
}

/**
 * Writes over a prefab's file so that nothing can be read from it, without touching anything in memory.
 *
 * The prefab's generated class stays in memory, so loading would still build its instances from it, while the metadata
 * cannot read the template they were written against. (Without the class in memory loading cannot find it at all and
 * creates no instance, EIssue::ClassMissing, which needs the class out of memory: ManualOnly.EntityMetaData.Parity.MissingPrefab.)
 *
 * Overwritten rather than moved or deleted, which a loaded package's open file handle refuses outright; see
 * DetachLoader, which has to run first. Nothing in memory is edited either way, so the prefab, its generated class
 * and every instance placed from it are left exactly as they are and only the bytes have to be put back.
 */
static bool MakeFileUnreadable(const FString& InFilename)
{
	// Not a package header, so the reader the metadata scan uses refuses the file and the class reads as having no
	// template at all.
	const TArray<uint8> NotAPackage = { 0, 0, 0, 0, 0, 0, 0, 0 };
	return FFileHelper::SaveArrayToFile(NotAPackage, *InFilename);
}

/**
 * Puts the file back byte for byte, and drops what was read from it while it was gone.
 *
 * Invalidating is what tells the class metadata to read the package again, and the world store to fold its retained
 * overrides onto the values that reappear. Without it the negative cached in between stands for the rest of the session
 * and every later test resolves against nothing.
 */
static bool RestoreFile(const TCHAR* InPackageName, const FString& InFilename, const TArray<uint8>& InOriginalBytes)
{
	if (InFilename.IsEmpty() || InOriginalBytes.IsEmpty())
	{
		return false;
	}

	if (!FFileHelper::SaveArrayToFile(InOriginalBytes, *InFilename))
	{
		return false;
	}

	if (UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get())
	{
		ClassMetaData->InvalidatePackage(FName(InPackageName));
	}

	return true;
}

/** A package file a scenario rewrites, with the bytes it is put back to. */
struct FKeptFile
{
	FName PackageName;
	FString Filename;
	TArray<uint8> Bytes;
};

/**
 * The loaded template entity packages of the prefab whose package is InPrefabPackage (below "<InPrefabPackage>/": its template saves its
 * owned entities in packages of their own), each with its file's bytes. Both empty when the template saves them in the prefab's package.
 * False when a file could not be read.
 */
static bool KeepTemplateEntityPackages(const FString& InPrefabPackage, TArray<UPackage*>& OutPackages, TArray<FKeptFile>& OutFiles)
{
	OutPackages.Reset();
	OutFiles.Reset();
	const FString Prefix = InPrefabPackage + TEXT("/");
	for (TObjectIterator<UPackage> It; It; ++It)
	{
		if (It->GetName().StartsWith(Prefix))
		{
			FKeptFile& Kept = OutFiles.AddDefaulted_GetRef();
			Kept.PackageName = It->GetFName();
			Kept.Filename = FileOfPackage(*It->GetName());
			if (!FFileHelper::LoadFileToArray(Kept.Bytes, *Kept.Filename))
			{
				return false;
			}
			OutPackages.Add(*It);
		}
	}
	return true;
}

/**
 * Puts the template entity package files back byte for byte, and drops what was read from them, as RestoreFile does for the prefab's file.
 * Called before RestoreFile puts the prefab's file back.
 */
static bool RestoreTemplateEntityFiles(TConstArrayView<FKeptFile> InFiles)
{
	bool bRestored = true;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	for (const FKeptFile& Kept : InFiles)
	{
		bRestored &= FFileHelper::SaveArrayToFile(Kept.Bytes, *Kept.Filename);
		if (ClassMetaData != nullptr)
		{
			ClassMetaData->InvalidatePackage(Kept.PackageName);
		}
	}
	return bRestored;
}

} // namespace UE::EntityMetaData::Tests::OrphanedOverrides

/**
 * An overrides-only payload with no template to fold onto is reported as unusable metadata rather than served as a finished value.
 *
 * The distinction this rests on cannot be made by looking at a payload. An override record is sparse at every level:
 * one written at a level with no base names what that level set relative to the class defaults, one written against a
 * base names what it overrode relative to that base, and the two read the same. The writer therefore records which it
 * was, and this test holds both halves of that: the flag is on disk, and the reader acts on it.
 *
 * What acting on it buys is not a better value -- it is the knowledge that the value cannot be completed. An entity
 * that wrote only its overrides expected a template to supply the rest, and when that template cannot be read, everything the
 * entity inherited rather than wrote is missing. The class defaults wearing the override would be exactly the shape of
 * answer a consumer must not believe, so nothing is resolved for the entity, and the flag says why.
 *
 * Three ways of losing the template while loading still builds the instances, each followed by putting the file back:
 * - the prefab saved before entity metadata existed (saved here with save.PackageOffsetTableEnabled off: no offset table,
 *   so no section), whose entities are still read from its exports but hold no record;
 * - the prefab saved with an offset table and a section but no entity record (records suppressed for the save, the other
 *   payloads still written): an offset table, or a section, is not what says a package has entity metadata, a record is;
 * - the prefab's file unreadable while its generated class stays in memory.
 * A prefab whose class loading cannot find at all is a different case -- loading creates no instance --, checked in a fresh
 * process by ManualOnly.EntityMetaData.Parity.MissingPrefab.
 *
 * Case16_FlaggedUntouched, the gym's untouched instance of Prefab_FlaggedBase, carries the smallest case on its own: the instance's one
 * entry is the record of the transform that placing the instance overrode, so nothing else can be the reason the instance is flagged.
 *
 * Runs against the packages on disk of the gym generated in the test's own folder (PrepareGym); without the flag on disk it fails.
 *
 * The prefab's file is put back byte for byte however this ends (the test folder's packages are checked when it ends), and the one
 * in-memory edit (an unresolved component pushed onto the parent's composed record for the world transform check) is undone.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataOrphanedOverridesTest, UE_ENTITY_METADATA_MANUAL_TESTS ".OrphanedOverridesAreFlagged", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataOrphanedOverridesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::OrphanedOverrides;

	// Making a template unreadable means leaving something unreadable where a package belongs, and the asset registry
	// reports that at error level when the metadata scan opens the file. Registered so occurrences are ignored rather
	// than required: the test must not fail on an error it caused on purpose, and must not depend on the asset
	// registry choosing to log it either.
	AddExpectedMessagePlain(TEXT("Package is unloadable"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, /*Occurrences*/ -1);
	// Reading the unreadable prefab's file again (its package invalidated, then FindOrLoad) fails once: the linker finds no package summary
	// in its 8 bytes, the metadata cannot open it as a package, and its instances read as Unavailable
	AddExpectedMessagePlain(TEXT("Failed to read package file summary"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("as a package"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("the readers return Unavailable for the instances of"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("OrphanedOverridesAreFlagged"));
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MapFilename))
	{
		return true;
	}
	const FString FlaggedPrefabPackage = UE::EntityMetaData::Tests::Content::GymPackage(TestContent.GetPackagePath(), TEXT("Prefab_FlaggedBase"));
	const FString PrefabFilename = FileOfPackage(*FlaggedPrefabPackage);
	UTEST_FALSE("The gym's Prefab_FlaggedBase has a file", PrefabFilename.IsEmpty());

	// What the map says on disk, read the way a package reader reads it: no linker, nothing loaded. This is the write
	// side of the flag, and it is checked before anything is resolved so a failure here is not confused with one in
	// the reader. The gym's main map saves one file per entity: its records are in the map file and in the entity packages next to it
	// (the folder named after the map), so every package file of the map is read.
	{
		TArray<FString> PackageFiles = { MapFilename };
		IFileManager::Get().FindFilesRecursive(PackageFiles, *FPaths::Combine(FPaths::GetPath(MapFilename), FPaths::GetBaseFilename(MapFilename)), *(FString(TEXT("*")) + FPackageName::GetAssetPackageExtension()), /*Files*/ true, /*Directories*/ false, /*bClearFileNames*/ false);

		// Whether a record holds only overrides on top of a prefab is said by the record itself.
		const UScriptStruct* RecordStruct = FEntityMetaDataSavedRecord::StaticStruct();
		int32 NumRecords = 0;
		int32 NumOverridesOnly = 0;
		// The package files of the map whose structured metadata could not be opened: listed in an info
		TArray<FString> UnreadFiles;
		// The two records the test looks at, wherever they are: found, and holding only overrides
		bool bUntouchedFound = false;
		bool bUntouchedRelative = false;
		FString UntouchedObjectPath;
		bool bPartialFound = false;
		bool bPartialRelative = false;
		for (const FString& PackageFile : PackageFiles)
		{
			// Read through the package reader, which also reads the import and export tables the structured metadata's entries point into
			FPackageReader Reader;
			UE::PackageStructuredMetadata::FReader MetaDataReader;
			if (!Reader.OpenPackageFile(PackageFile) || !UE::PackageStructuredMetadata::OpenReader(Reader, MetaDataReader))
			{
				TestFalse(*FString::Printf(TEXT("The structured metadata of the map's file '%s' was read from disk"), *PackageFile), PackageFile == MapFilename);
				UnreadFiles.Add(FPaths::GetCleanFilename(PackageFile));
				continue;
			}
			auto IsRelativeToPrefab = [&MetaDataReader](const UE::PackageStructuredMetadata::FReader::FEntryInfo& Entry)
			{
				FEntityMetaDataSavedRecord Record;
				return MetaDataReader.Read(Entry.ObjectPath, Record) && Record.Base == EEntityMetaDataRecordBase::Prefab;
			};
			for (const UE::PackageStructuredMetadata::FReader::FEntryInfo& Entry : MetaDataReader.GetEntries())
			{
				if (Entry.Struct == RecordStruct)
				{
					++NumRecords;
					NumOverridesOnly += IsRelativeToPrefab(Entry) ? 1 : 0;
				}
			}
			if (const UE::PackageStructuredMetadata::FReader::FEntryInfo* UntouchedEntry = FindEntry(MetaDataReader, UntouchedInstancePath, RecordStruct))
			{
				bUntouchedFound = true;
				bUntouchedRelative = IsRelativeToPrefab(*UntouchedEntry);
				UntouchedObjectPath = UntouchedEntry->ObjectPath.ToString();
			}
			if (const UE::PackageStructuredMetadata::FReader::FEntryInfo* PartialEntry = FindEntry(MetaDataReader, PartialOverrideChildPath, RecordStruct))
			{
				bPartialFound = true;
				bPartialRelative = IsRelativeToPrefab(*PartialEntry);
			}
		}
		AddInfo(FString::Printf(TEXT("%d of the map's %d override records (%d package files) hold only overrides on top of a prefab."), NumOverridesOnly, NumRecords, PackageFiles.Num()));
		if (!UnreadFiles.IsEmpty())
		{
			AddInfo(FString::Printf(TEXT("%d package files of the map have no readable structured metadata: %s."), UnreadFiles.Num(), *FString::Join(UnreadFiles, TEXT(", "))));
		}

		UTEST_TRUE("The map holds records relative to a prefab at all", NumOverridesOnly > 0);
		UTEST_TRUE("The map also holds records relative to class defaults, so the flag distinguishes rather than being set on everything", NumOverridesOnly < NumRecords);

		UTEST_TRUE("The untouched instance wrote an override record", bUntouchedFound);
		UTEST_TRUE("The untouched instance's record says it holds only overrides", bUntouchedRelative);
		AddInfo(FString::Printf(TEXT("'%s' is recorded as '%s'."), *GymLookup::DescribeBaseNamePath(UntouchedInstancePath), *UntouchedObjectPath));

		UTEST_TRUE("The partially overridden child wrote an override record", bPartialFound);
		UTEST_TRUE("The partially overridden child's record says it holds only overrides", bPartialRelative);
	}

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);

	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The gym map loaded", World);

	const UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available to resolve against", ClassMetaData);

	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	const UE::EntityMetaData::FEntityMetaDataId UntouchedStoreEntityId = GymLookup::FindRecord(Store, UntouchedInstancePath);
	const UE::EntityMetaData::FEntityMetaDataId PartialStoreEntityId = GymLookup::FindRecord(Store, PartialOverrideChildPath);
	const UE::EntityMetaData::FEntityMetaDataId ControlStoreEntityId = GymLookup::FindRecord(Store, ControlInstancePath);
	UTEST_TRUE("The untouched instance is in the metadata", UntouchedStoreEntityId.IsSet());
	UTEST_TRUE("The partially overridden child is in the metadata", PartialStoreEntityId.IsSet());
	UTEST_TRUE("The control instance is in the metadata", ControlStoreEntityId.IsSet());

	// Taken from the store rather than assumed, and fetched before the file goes away so the class is cached: what is
	// being removed is a template a reader can find, which is the only way its absence proves anything.
	const FTopLevelAssetPath FlaggedClassPath = Store.GetClassPath(UntouchedStoreEntityId);
	UTEST_TRUE("The untouched instance's class is the prefab's generated class", FlaggedClassPath.GetPackageName() == FName(*FlaggedPrefabPackage));
	UTEST_NOT_NULL("The prefab's metadata is readable to begin with", ClassMetaData->FindOrLoad(FlaggedClassPath));

	// Healthy content: both entities are usable, and the child resolves its own field (TranslucencySortPriority 7) and the field it
	// inherits from Prefab_FlaggedBase (CastShadow off).
	// The issues are printed rather than merely counted, because a pre-existing one would make everything below it
	// meaningless and the reason has to be readable from the failure alone.
	if (!Store.IsEntityUsable(UntouchedStoreEntityId))
	{
		AddError(FString::Printf(TEXT("'%s' already reports %s before anything was done to the gym."), *Store.GetEntityPath(UntouchedStoreEntityId).ToString(), *LexToString(Store.GetEntityIssues(UntouchedStoreEntityId))));
		return false;
	}
	if (!Store.IsEntityUsable(PartialStoreEntityId))
	{
		AddError(FString::Printf(TEXT("'%s' already reports %s before anything was done to the gym."), *Store.GetEntityPath(PartialStoreEntityId).ToString(), *LexToString(Store.GetEntityIssues(PartialStoreEntityId))));
		return false;
	}

	// Whatever the control says now is what it has to keep saying: the point is that nothing about it changes, not
	// that it is free of every issue the gym might have.
	const EIssue ControlIssuesBefore = Store.GetEntityIssues(ControlStoreEntityId);

	FEntityMetaDataMeshComponentValues Before;
	{
		const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		UTEST_TRUE("The child resolves a visualization", UE::EntityMetaData::Tests::Utils::ResolveMeshValues(*Tree, Tree->FindByStoreEntity(PartialStoreEntityId), Before));
	}
	UTEST_FALSE("The field the child inherits comes from the prefab, not from the class defaults", Before.CastShadow);
	UTEST_EQUAL("The field the child overrode is its own", Before.TranslucencySortPriority, int64(7));

	const FString PrefabHashBefore = HashOfFile(PrefabFilename);
	TArray<uint8> PrefabBytesBefore;
	UTEST_TRUE("The prefab's original bytes were kept, so its file can be put back exactly", FFileHelper::LoadFileToArray(PrefabBytesBefore, *PrefabFilename));
	// The template entities' own packages, when the prefab's template saves its owned entities in packages of their own: their records
	// are the template's metadata as much as the prefab package's are, so a scenario that saves the prefab without metadata saves them
	// without it too
	TArray<UPackage*> TemplateEntityPackages;
	TArray<FKeptFile> TemplateEntityFiles;
	UTEST_TRUE("The template entity packages' original bytes were kept, so their files can be put back exactly", KeepTemplateEntityPackages(FlaggedPrefabPackage, TemplateEntityPackages, TemplateEntityFiles));
	AddInfo(FString::Printf(TEXT("Prefab_FlaggedBase's template saves %d entities in packages of their own."), TemplateEntityPackages.Num()));
	const auto SaveTemplateEntityPackages = [&TemplateEntityPackages]()
	{
		return TemplateEntityPackages.IsEmpty() || UEditorLoadingAndSavingUtils::SavePackages(TemplateEntityPackages, /*bOnlyDirty*/ false);
	};

	// Registered before the file is touched, so it is restored however this test ends.
	bool bFileRestored = false;
	ON_SCOPE_EXIT
	{
		if (!bFileRestored)
		{
			RestoreTemplateEntityFiles(TemplateEntityFiles);
			RestoreFile(*FlaggedPrefabPackage, PrefabFilename, PrefabBytesBefore);
		}
	};

	// Checks one way of losing the template: both entities flagged BaseUnavailable and unusable, nothing resolved for the child
	// (no guessed value: the class defaults wearing its override would read as plausible and be wrong), and the control instance
	// unaffected.
	auto CheckBaseUnavailable = [this, &Store, ClassMetaData, UntouchedStoreEntityId, PartialStoreEntityId, ControlStoreEntityId, ControlIssuesBefore](const TCHAR* How)
	{
		// The single-property case, which shape inference could never have reached: one entry, overrides only, no base.
		const EIssue UntouchedIssues = Store.GetEntityIssues(UntouchedStoreEntityId);
		if (!EnumHasAnyFlags(UntouchedIssues, EIssue::BaseUnavailable))
		{
			AddError(FString::Printf(TEXT("%s: '%s' wrote a single-property overrides-only payload and was not flagged BaseUnavailable; issues are %s."), How, *Store.GetEntityPath(UntouchedStoreEntityId).ToString(), *LexToString(UntouchedIssues)));
		}
		TestFalse(FString::Printf(TEXT("%s: the instance whose only overrides lost their base is not usable"), How), Store.IsEntityUsable(UntouchedStoreEntityId));

		// The multi-property case: what the child inherited is gone with the template, so nothing is resolved for it at all.
		const EIssue PartialIssues = Store.GetEntityIssues(PartialStoreEntityId);
		if (!EnumHasAnyFlags(PartialIssues, EIssue::BaseUnavailable))
		{
			AddError(FString::Printf(TEXT("%s: '%s' wrote overrides with no base and was not flagged BaseUnavailable; issues are %s."), How, *Store.GetEntityPath(PartialStoreEntityId).ToString(), *LexToString(PartialIssues)));
		}
		TestFalse(FString::Printf(TEXT("%s: the child whose overrides lost their base is not usable"), How), Store.IsEntityUsable(PartialStoreEntityId));
		TestFalse(FString::Printf(TEXT("%s: neither instance is dropped: loading still builds them"), How), EnumHasAnyFlags(UntouchedIssues | PartialIssues, EIssue::ClassMissing | EIssue::TemplateChildMissing));

		// The store as it is now, read through its nodes
		const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const UE::EntityMetaData::Read::FResolvedEntityId PartialNode = Tree->FindByStoreEntity(PartialStoreEntityId);
		TestTrue(FString::Printf(TEXT("%s: the child has a node: loading still builds it"), How), PartialNode.IsSet());
		FEntityMetaDataMeshComponentValues Orphaned;
		TestFalse(FString::Printf(TEXT("%s: the child resolves no visualization rather than a guess"), How), UE::EntityMetaData::Tests::Utils::ResolveMeshValues(*Tree, PartialNode, Orphaned));

		// The read result says so: Unavailable, with BaseUnavailable among its issues, and the output untouched
		{
			FEntityMetaDataMeshComponentValues Untouched;
			Untouched.TranslucencySortPriority = 4321;
			const UE::EntityMetaData::Read::FReadResult Read = UE::EntityMetaData::Read::ReadComponentValues(*Tree, PartialNode, Untouched);
			TestTrue(FString::Printf(TEXT("%s: the child's visualization reads Unavailable"), How), Read.Status == UE::EntityMetaData::Read::EReadStatus::Unavailable && !Read.HasOutput());
			TestTrue(FString::Printf(TEXT("%s: its read result has BaseUnavailable among its issues"), How), EnumHasAnyFlags(Read.Issues, EIssue::BaseUnavailable));
			TestEqual(FString::Printf(TEXT("%s: the output is untouched"), How), Untouched.TranslucencySortPriority, int64(4321));
		}

		// Targeted, not blanket: an instance of another prefab, whose prefab is still readable, is unaffected.
		const EIssue ControlIssuesAfter = Store.GetEntityIssues(ControlStoreEntityId);
		if (ControlIssuesAfter != ControlIssuesBefore)
		{
			AddError(FString::Printf(TEXT("%s: '%s' derives from a prefab that is still readable yet went from %s to %s."), How, *Store.GetEntityPath(ControlStoreEntityId).ToString(), *LexToString(ControlIssuesBefore), *LexToString(ControlIssuesAfter)));
		}
	};

	// Recovery, which is the other half of flagging afresh on every fold: a template that can be read again turns orphaned
	// overrides back into ordinary ones.
	auto CheckRecovered = [this, &Store, ClassMetaData, UntouchedStoreEntityId, PartialStoreEntityId](const TCHAR* How)
	{
		TestTrue(FString::Printf(TEXT("%s: the instance is usable again once its template is back"), How), Store.IsEntityUsable(UntouchedStoreEntityId));
		TestTrue(FString::Printf(TEXT("%s: the child is usable again once its template is back"), How), Store.IsEntityUsable(PartialStoreEntityId));

		// The store as it is now, read through its nodes
		const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const UE::EntityMetaData::Read::FResolvedEntityId PartialNode = Tree->FindByStoreEntity(PartialStoreEntityId);
		FEntityMetaDataMeshComponentValues After;
		const bool bResolves = UE::EntityMetaData::Tests::Utils::ResolveMeshValues(*Tree, PartialNode, After);
		TestTrue(FString::Printf(TEXT("%s: the child resolves a visualization once its template is back"), How), bResolves);
		TestFalse(FString::Printf(TEXT("%s: the inherited field is the prefab's again"), How), bResolves && After.CastShadow);
		TestEqual(FString::Printf(TEXT("%s: the overridden field was never disturbed"), How), bResolves ? After.TranslucencySortPriority : int64(-1), int64(7));

		// The same reader that read Unavailable while the template was gone reads Valid again
		FEntityMetaDataMeshComponentValues Read;
		const UE::EntityMetaData::Read::FReadResult Result = UE::EntityMetaData::Read::ReadComponentValues(*Tree, PartialNode, Read);
		TestTrue(FString::Printf(TEXT("%s: the child's visualization reads Valid once its template is back"), How), Result.Status == UE::EntityMetaData::Read::EReadStatus::Valid && Result.Issues == EIssue::None);
		TestEqual(FString::Printf(TEXT("%s: with the overridden field"), How), Result.HasOutput() ? Read.TranslucencySortPriority : int64(-1), int64(7));
	};

	// 1. The prefab saved before entity metadata existed: no package offset table, so no section could be written. Loading
	// builds its instances normally; the metadata reads the template's entities but no record for them.
	{
		UPackage* PrefabPackage = FindPackage(nullptr, *FlaggedPrefabPackage);
		UTEST_NOT_NULL("The prefab's package is loaded, so it can be saved as an older editor would have", PrefabPackage);
		{
			UE::EntityMetaData::Tests::Utils::FScopedBoolCVar NoOffsetTable(UE::EntityMetaData::Tests::Utils::SettingNames::PackageOffsetTable, false);
			UTEST_NOT_NULL("save.PackageOffsetTableEnabled exists", NoOffsetTable.Variable);
			UTEST_TRUE("The prefab was saved without its offset table", UE::EntityMetaData::Tests::Utils::SavePrefab(*CastChecked<UEntityPrefab>(PrefabPackage->FindAssetInPackage())));
			UTEST_TRUE("The prefab's template entity packages were saved without their offset tables", SaveTemplateEntityPackages());
		}
		{
			FPackageReader Reader;
			UTEST_TRUE("The prefab saved without metadata reads as a package", Reader.OpenPackageFile(PrefabFilename));
			UTEST_FALSE("The prefab saved without metadata has no offset table", Reader.GetPackageFileSummary().HasOffsetTable());
		}
		UTEST_TRUE("The class metadata says the prefab has no metadata", ClassMetaData->GetPackageState(FlaggedClassPath) == UE::EntityMetaData::EEntityClassPackageState::WithoutMetaData);
		const UE::EntityMetaData::FEntityClassMetaData* WithoutMetaData = ClassMetaData->FindOrLoad(FlaggedClassPath);
		UTEST_NOT_NULL("The prefab's entities are still read from its exports", WithoutMetaData);
		UTEST_TRUE("The prefab is read as having no metadata", WithoutMetaData->PackageState == UE::EntityMetaData::EEntityClassPackageState::WithoutMetaData);
		CheckBaseUnavailable(TEXT("Prefab saved without metadata"));

		UTEST_TRUE("The template entity packages' files were put back after the save without metadata", RestoreTemplateEntityFiles(TemplateEntityFiles));
		UTEST_TRUE("The prefab's file was put back after the save without metadata", RestoreFile(*FlaggedPrefabPackage, PrefabFilename, PrefabBytesBefore));
		UTEST_EQUAL("The prefab's file is byte for byte what it was", HashOfFile(PrefabFilename), PrefabHashBefore);
		CheckRecovered(TEXT("Prefab saved without metadata"));

		// A world transform is Stale when an ancestor's local transform is: a component of the parent compose could not resolve (put
		// in its composed record here, as composing records one whose class is not in memory) leaves the child's own transform Valid
		// and its world transform Stale, naming the parent's unknown component, with the same value
		{
			const FEntityMetaDataId ParentStoreEntityId = Store.GetParent(PartialStoreEntityId);
			UTEST_TRUE("World transform: the child has a parent record", ParentStoreEntityId.IsSet());
			const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			FEntityMetaDataComposedRecord* ParentRecord = const_cast<FEntityMetaDataComposedRecord*>(Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(ParentStoreEntityId)));
			UTEST_NOT_NULL("World transform: the parent has a composed record", ParentRecord);
			const Read::FResolvedEntityId Child = Tree->FindByStoreEntity(PartialStoreEntityId);
			FTransform WorldBefore;
			TestTrue(TEXT("World transform: Valid while every ancestor is"), Read::BuildWorldTransform(*Tree, Child, WorldBefore).Status == Read::EReadStatus::Valid);
			const FName UnknownName(TEXT("OrphanedOverridesTest_Unknown"));
			ParentRecord->UncomposedComponents.AddDefaulted_GetRef().Name = UnknownName;
			FEntityMetaDataTransformComponentValues Local;
			const Read::FReadResult LocalRead = Read::ReadComponentValues(*Tree, Child, Local);
			// Read through a tree made after the change: the first tree keeps the world transform it cached (no flush follows a record changed
			// in place)
			const TUniquePtr<Read::FResolvedEntityTree> TreeAfter = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			FTransform After;
			const Read::FReadResult WorldRead = Read::BuildWorldTransform(*TreeAfter, TreeAfter->FindByStoreEntity(PartialStoreEntityId), After);
			ParentRecord->UncomposedComponents.Pop();
			TestTrue(TEXT("World transform: the child's own transform is still Valid"), LocalRead.Status == Read::EReadStatus::Valid);
			TestTrue(TEXT("World transform: Stale through the parent"), WorldRead.Status == Read::EReadStatus::Stale);
			TestTrue(TEXT("World transform: its unresolved components name the parent's unknown component"), WorldRead.UnresolvedComponents.Contains(UnknownName));
			TestTrue(TEXT("World transform: the value is still the one composed"), WorldRead.HasOutput() && After.Equals(WorldBefore));
		}
	}

	// 1b. The prefab saved with an offset table, and a section holding another object's payload, but no entity record: what a save
	// writes when nothing writes entity metadata (Entity.PackageStructuredMetadataEnabled off) while the offset table is on and
	// another object of the package adds structured metadata. Loading builds its instances normally; the metadata has no record to
	// compose them against, exactly as without an offset table: a section is not what says a package has metadata, a record is.
	{
		UPackage* PrefabPackage = FindPackage(nullptr, *FlaggedPrefabPackage);
		UTEST_NOT_NULL("The prefab's package is loaded, so it can be saved without records", PrefabPackage);
		{
			UE::EntityMetaData::Tests::Utils::FScopedBoolCVar WithOffsetTable(UE::EntityMetaData::Tests::Utils::SettingNames::PackageOffsetTable, true);
			UTEST_NOT_NULL("save.PackageOffsetTableEnabled exists", WithOffsetTable.Variable);
			UE::EntityMetaData::Tests::Utils::FScopedBoolCVar WithoutEntityMetaData(UE::EntityMetaData::Tests::Utils::SettingNames::PackageStructuredMetadata, false);
			UTEST_NOT_NULL("Entity.PackageStructuredMetadataEnabled exists", WithoutEntityMetaData.Variable);
			UEntityMetaDataTestSectionPayloadSource* PayloadSource = NewObject<UEntityMetaDataTestSectionPayloadSource>(PrefabPackage, TEXT("OrphanedOverridesTest_SectionPayloadSource"), RF_Public | RF_Standalone);
			const bool bSaved = UE::EntityMetaData::Tests::Utils::SavePrefab(*CastChecked<UEntityPrefab>(PrefabPackage->FindAssetInPackage())) && SaveTemplateEntityPackages();
			PayloadSource->ClearFlags(RF_Public | RF_Standalone);
			PayloadSource->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
			PayloadSource->MarkAsGarbage();
			UTEST_TRUE("The prefab and its template entity packages were saved without entity records", bSaved);
		}
		{
			FPackageReader Reader;
			UTEST_TRUE("The prefab saved without records reads as a package", Reader.OpenPackageFile(PrefabFilename));
			UTEST_TRUE("The prefab saved without records still has an offset table", Reader.GetPackageFileSummary().HasOffsetTable());
			UE::PackageStructuredMetadata::FReader MetaDataReader;
			UTEST_TRUE("The prefab saved without records has a structured metadata section", UE::PackageStructuredMetadata::OpenReader(Reader, MetaDataReader));
			bool bOtherPayload = false;
			bool bRecord = false;
			for (const UE::PackageStructuredMetadata::FReader::FEntryInfo& Entry : MetaDataReader.GetEntries())
			{
				bOtherPayload |= Entry.Struct == FEntityMetaDataTestSectionPayload::StaticStruct();
				bRecord |= Entry.Struct == FEntityMetaDataSavedRecord::StaticStruct();
			}
			TestTrue(TEXT("The section holds the other object's payload"), bOtherPayload);
			TestFalse(TEXT("The section holds no entity record"), bRecord);
		}
		UTEST_TRUE("The class metadata says the prefab without records has no metadata", ClassMetaData->GetPackageState(FlaggedClassPath) == UE::EntityMetaData::EEntityClassPackageState::WithoutMetaData);
		CheckBaseUnavailable(TEXT("Prefab saved with an offset table but no record"));

		UTEST_TRUE("The template entity packages' files were put back after the save without records", RestoreTemplateEntityFiles(TemplateEntityFiles));
		UTEST_TRUE("The prefab's file was put back after the save without records", RestoreFile(*FlaggedPrefabPackage, PrefabFilename, PrefabBytesBefore));
		UTEST_EQUAL("The prefab's file is byte for byte what it was", HashOfFile(PrefabFilename), PrefabHashBefore);
		CheckRecovered(TEXT("Prefab saved with an offset table but no record"));
	}

	// 2. The prefab's file unreadable while its generated class stays in memory: loading would still build its instances from
	// that class, so they are kept, while the metadata cannot read the template.
	{
		DetachLoader(*FlaggedPrefabPackage);
		UTEST_TRUE("The prefab's file was made unreadable", MakeFileUnreadable(PrefabFilename));

		// Dropping what was read from the package is what re-asks the question. The map is never reread: its records and
		// its retained overrides are the same ones, and only what they resolve against has changed.
		ClassMetaData->InvalidatePackage(FName(*FlaggedPrefabPackage));
		UTEST_NULL("The prefab's metadata is no longer readable", ClassMetaData->FindOrLoad(FlaggedClassPath));
		UTEST_TRUE("The class metadata says the prefab cannot be read", ClassMetaData->GetPackageState(FlaggedClassPath) == UE::EntityMetaData::EEntityClassPackageState::Unreadable);
		CheckBaseUnavailable(TEXT("Prefab unreadable"));

		UTEST_TRUE("The prefab's file was put back", RestoreFile(*FlaggedPrefabPackage, PrefabFilename, PrefabBytesBefore));
		bFileRestored = true;
		UTEST_EQUAL("The prefab's file is byte for byte what it was", HashOfFile(PrefabFilename), PrefabHashBefore);
		CheckRecovered(TEXT("Prefab unreadable"));
	}

	return true;
}

/**
 * A derived prefab saved without entity metadata between an instance and a parent level that has it: what the derived prefab set is unknown,
 * so its instances are flagged BaseUnavailable rather than composed onto the parent level's values, which would read as plausible and miss
 * whatever the derived prefab changed (loading applies them).
 *
 * Prefab_Derived (deriving from Prefab_Base) is saved here with save.PackageOffsetTableEnabled off, as an editor older than entity metadata
 * would have saved it: its entities are still read from its exports, without a record, while Prefab_Base keeps its records. The untouched
 * instance Case11_DerivedUntouched, whose root's own record holds only its placement, is then flagged; once the file is put back it is
 * usable again. An instance of Prefab_Base is unaffected.
 *
 * Runs against the gym generated in the test's own folder (PrepareGym). The prefab's file is put back byte for byte however this ends (the
 * test folder's packages are checked when it ends).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataOrphanedOverridesDerivedPrefabTest, UE_ENTITY_METADATA_MANUAL_TESTS ".DerivedPrefabWithoutMetaDataIsFlagged", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataOrphanedOverridesDerivedPrefabTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::OrphanedOverrides;

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("DerivedPrefabWithoutMetaDataIsFlagged"));
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MapFilename))
	{
		return true;
	}
	const FString DerivedPrefabPackage = UE::EntityMetaData::Tests::Content::GymPackage(TestContent.GetPackagePath(), TEXT("Prefab_Derived"));
	const FString PrefabFilename = FileOfPackage(*DerivedPrefabPackage);
	UTEST_FALSE("The gym's Prefab_Derived has a file", PrefabFilename.IsEmpty());

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The gym map loaded", World);
	const UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	const FEntityMetaDataId InstanceStoreEntityId = GymLookup::FindRecord(Store, DerivedUntouchedInstancePath);
	const FEntityMetaDataId ChildStoreEntityId = GymLookup::FindRecord(Store, DerivedBaseValueChildPath);
	const FEntityMetaDataId ControlStoreEntityId = GymLookup::FindRecord(Store, ControlInstancePath);
	UTEST_TRUE("The derived prefab's untouched instance is in the metadata", InstanceStoreEntityId.IsSet());
	UTEST_TRUE("The control instance is in the metadata", ControlStoreEntityId.IsSet());
	const FTopLevelAssetPath DerivedClassPath = Store.GetClassPath(InstanceStoreEntityId);
	UTEST_TRUE("The instance's class is Prefab_Derived's generated class", DerivedClassPath.GetPackageName() == FName(*DerivedPrefabPackage));
	const FEntityClassMetaData* DerivedClass = ClassMetaData->FindOrLoad(DerivedClassPath);
	UTEST_NOT_NULL("Prefab_Derived's metadata is readable to begin with", DerivedClass);
	const FTopLevelAssetPath BaseClassPath = DerivedClass->ParentClassPath;
	UTEST_TRUE("Prefab_Derived derives from a prefab read with its metadata", ClassMetaData->GetPackageState(BaseClassPath) == EEntityClassPackageState::WithMetaData);
	UTEST_TRUE("The instance is usable to begin with", Store.IsEntityUsable(InstanceStoreEntityId));
	const EIssue ControlIssuesBefore = Store.GetEntityIssues(ControlStoreEntityId);

	TArray<uint8> PrefabBytesBefore;
	UTEST_TRUE("Prefab_Derived's original bytes were kept", FFileHelper::LoadFileToArray(PrefabBytesBefore, *PrefabFilename));
	bool bFileRestored = false;
	ON_SCOPE_EXIT
	{
		if (!bFileRestored)
		{
			RestoreFile(*DerivedPrefabPackage, PrefabFilename, PrefabBytesBefore);
		}
	};

	UPackage* PrefabPackage = FindPackage(nullptr, *DerivedPrefabPackage);
	UTEST_NOT_NULL("Prefab_Derived's package is loaded, so it can be saved as an older editor would have", PrefabPackage);
	{
		UE::EntityMetaData::Tests::Utils::FScopedBoolCVar NoOffsetTable(UE::EntityMetaData::Tests::Utils::SettingNames::PackageOffsetTable, false);
		UTEST_NOT_NULL("save.PackageOffsetTableEnabled exists", NoOffsetTable.Variable);
		UTEST_TRUE("Prefab_Derived was saved without its offset table", UE::EntityMetaData::Tests::Utils::SavePrefab(*CastChecked<UEntityPrefab>(PrefabPackage->FindAssetInPackage())));
	}
	UTEST_TRUE("The class metadata says Prefab_Derived has no metadata", ClassMetaData->GetPackageState(DerivedClassPath) == EEntityClassPackageState::WithoutMetaData);
	UTEST_TRUE("Prefab_Base still has its metadata", ClassMetaData->GetPackageState(BaseClassPath) == EEntityClassPackageState::WithMetaData);

	const EIssue InstanceIssues = Store.GetEntityIssues(InstanceStoreEntityId);
	TestTrue(*FString::Printf(TEXT("The instance of the prefab saved without metadata is flagged BaseUnavailable (issues: %s)"), *LexToString(InstanceIssues)), EnumHasAnyFlags(InstanceIssues, EIssue::BaseUnavailable));
	TestFalse(TEXT("The instance is not usable"), Store.IsEntityUsable(InstanceStoreEntityId));
	if (ChildStoreEntityId.IsSet())
	{
		AddInfo(FString::Printf(TEXT("'%s' (overrode a value Prefab_Base set) reads %s."), *Store.GetEntityPath(ChildStoreEntityId).ToString(), *LexToString(Store.GetEntityIssues(ChildStoreEntityId))));
	}
	TestTrue(TEXT("The instance of Prefab_Base is unaffected"), Store.GetEntityIssues(ControlStoreEntityId) == ControlIssuesBefore);

	UTEST_TRUE("Prefab_Derived's file was put back", RestoreFile(*DerivedPrefabPackage, PrefabFilename, PrefabBytesBefore));
	bFileRestored = true;
	UTEST_TRUE("The class metadata reads Prefab_Derived with its metadata again", ClassMetaData->GetPackageState(DerivedClassPath) == EEntityClassPackageState::WithMetaData);
	TestTrue(*FString::Printf(TEXT("The instance is usable again once Prefab_Derived has its metadata (issues: %s)"), *LexToString(Store.GetEntityIssues(InstanceStoreEntityId))), Store.IsEntityUsable(InstanceStoreEntityId));
	return true;
}

namespace UE::EntityMetaData::Tests::StaleRecord
{

static const TCHAR* RedirectSource = TEXT("EntityMetaDataStaleRecordTest");

/** The generated class of the prefab whose package is InPrefabPackage. */
static FTopLevelAssetPath GetPrefabClassPath(const FString& InPrefabPackage)
{
	return FTopLevelAssetPath(*FString::Printf(TEXT("%s.%s_C"), *InPrefabPackage, *FPackageName::GetShortName(InPrefabPackage)));
}

static FCoreRedirect MakePropertyRedirect(const UClass& InClass, FName InOldName, FName InNewName)
{
	const FName PackageName = InClass.GetOutermost()->GetFName();
	return FCoreRedirect(ECoreRedirectFlags::Type_Property, FCoreRedirectObjectName(InOldName, InClass.GetFName(), PackageName), FCoreRedirectObjectName(InNewName, InClass.GetFName(), PackageName));
}

/** Rereads the metadata of the prefab whose package is InPrefabPackage and says whether any of its template entities is flagged StaleRecord. */
static bool IsAnyTemplateStale(const FString& InPrefabPackage, UEntityClassMetaData& InOutClassMetaData)
{
	InOutClassMetaData.InvalidatePackage(FName(*InPrefabPackage));
	const UE::EntityMetaData::FEntityClassMetaData* Class = InOutClassMetaData.FindOrLoad(GetPrefabClassPath(InPrefabPackage));
	if (Class == nullptr)
	{
		return false;
	}
	for (const UE::EntityMetaData::FEntityMetaDataId StoreEntityId : UE::EntityMetaData::Tests::Utils::GetAllEntityIds(Class->Templates))
	{
		if (EnumHasAnyFlags(Class->Templates.GetEntityIssues(StoreEntityId), UE::EntityMetaData::EIssue::StaleRecord))
		{
			return true;
		}
	}
	return false;
}

/** The mesh component of the first template entity of InClass whose composed record has a mesh component, or null. */
static const FEntityMetaDataComposedComponent* FindTemplateMeshComponent(const UE::EntityMetaData::FEntityClassMetaData& InClass)
{
	for (const UE::EntityMetaData::FEntityMetaDataId StoreEntityId : UE::EntityMetaData::Tests::Utils::GetAllEntityIds(InClass.Templates))
	{
		const FEntityMetaDataComposedRecord* Record = InClass.Templates.FindComposedRecord(StoreEntityId);
		if (const FEntityMetaDataComposedComponent* Mesh = Record != nullptr ? Record->FindComponentOfKeyType<verse::mesh_component>() : nullptr)
		{
			return Mesh;
		}
	}
	return nullptr;
}

/**
 * The text of the value the property named InVerseName resolves to on the template mesh component of the prefab whose package is
 * InPrefabPackage, in the generated record format, or an empty string. Rereads the prefab's metadata first.
 */
static FString GetComposedMeshValueText(const FString& InPrefabPackage, FName InVerseName, UEntityClassMetaData& InOutClassMetaData)
{
	InOutClassMetaData.InvalidatePackage(FName(*InPrefabPackage));
	const UE::EntityMetaData::FEntityClassMetaData* Class = InOutClassMetaData.FindOrLoad(GetPrefabClassPath(InPrefabPackage));
	const FEntityMetaDataComposedComponent* Mesh = Class != nullptr ? FindTemplateMeshComponent(*Class) : nullptr;
	const FProperty* Field = nullptr;
	const void* Value = Mesh != nullptr ? Mesh->FindPayloadValue(InVerseName, &Field) : nullptr;
	FString Text;
	if (Value != nullptr && Field != nullptr)
	{
		Field->ExportTextItem_Direct(Text, Value, nullptr, nullptr, PPF_None);
	}
	return Text;
}

/**
 * The template mesh component, whose class is at InMeshTypePath, of the prefab whose package is InPrefabPackage, the prefab loaded first, or null.
 * Matched by its outer chain: a template entity saved in a package of its own (its owner saves its owned entities as external files) has
 * that package as its package (GetPackage, GetOutermost), while its outers still end at the prefab's package.
 */
static const UObject* FindTemplateMeshObject(const FString& InPrefabPackage, const FTopLevelAssetPath& InMeshTypePath)
{
	LoadObject<UObject>(nullptr, *FString::Printf(TEXT("%s.%s"), *InPrefabPackage, *FPackageName::GetShortName(InPrefabPackage)));
	const UPackage* PrefabPackage = FindPackage(nullptr, *InPrefabPackage);
	if (PrefabPackage == nullptr)
	{
		return nullptr;
	}
	for (TObjectIterator<verse::mesh_component> It; It; ++It)
	{
		if (It->IsTemplate() && It->IsInOuter(PrefabPackage) && FTopLevelAssetPath(It->GetClass()) == InMeshTypePath)
		{
			return *It;
		}
	}
	return nullptr;
}

/**
 * The text of the property named InVerseName as a component of InSaved's class reads after loading InSaved's properties: InSaved's tagged
 * properties over its class defaults, read into a new object of the class (UStruct::SerializeTaggedProperties, which loading calls for
 * every object of a package, property redirects included). An empty string when the class has no such property.
 */
static FString GetLoadedValueText(const UObject& InSaved, FName InVerseName)
{
	UClass* Class = InSaved.GetClass();
	const FProperty* Property = UE::EntityMetaData::Rules::FindPropertyByVerseName(*Class, InVerseName);
	if (Property == nullptr)
	{
		return FString();
	}
	TArray<uint8> Tagged;
	{
		FObjectWriter Writer(Tagged);
		FStructuredArchiveFromArchive StructuredWriter(Writer);
		Class->SerializeTaggedProperties(StructuredWriter.GetSlot(), reinterpret_cast<uint8*>(const_cast<UObject*>(&InSaved)), Class, reinterpret_cast<uint8*>(Class->GetDefaultObject()));
	}
	UObject* Loaded = NewObject<UObject>(GetTransientPackage(), Class, NAME_None, RF_Transient);
	{
		FObjectReader Reader(Tagged);
		FStructuredArchiveFromArchive StructuredReader(Reader);
		Class->SerializeTaggedProperties(StructuredReader.GetSlot(), reinterpret_cast<uint8*>(Loaded), Class, reinterpret_cast<uint8*>(Class->GetDefaultObject()));
	}
	FString Text;
	Property->ExportTextItem_InContainer(Text, Loaded, nullptr, nullptr, PPF_None);
	Loaded->MarkAsGarbage();
	return Text;
}

/** The text of the class default of the property named InVerseName on the class at InClassPath, or an empty string. */
static FString GetClassDefaultText(const FTopLevelAssetPath& InClassPath, FName InVerseName)
{
	const UClass* Class = FindObject<UClass>(InClassPath);
	const FProperty* Property = Class != nullptr ? UE::EntityMetaData::Rules::FindPropertyByVerseName(*Class, InVerseName) : nullptr;
	FString Text;
	if (Property != nullptr)
	{
		Property->ExportTextItem_InContainer(Text, Class->GetDefaultObject(), nullptr, nullptr, PPF_None);
	}
	return Text;
}

/** The world store records whose path contains InEntityName: the record of the entity with that readable name and the records under it. */
static TArray<UE::EntityMetaData::FEntityMetaDataId> FindRecordsUnder(const UE::EntityMetaData::FEntityMetaDataStore& InStore, const TCHAR* InEntityName)
{
	TArray<UE::EntityMetaData::FEntityMetaDataId> Found;
	for (const UE::EntityMetaData::FEntityMetaDataId StoreEntityId : UE::EntityMetaData::Tests::Utils::GetAllEntityIds(InStore))
	{
		if (InStore.GetEntityPath(StoreEntityId).ToString().Contains(InEntityName))
		{
			Found.Add(StoreEntityId);
		}
	}
	return Found;
}

static int32 CountWithIssue(const UE::EntityMetaData::FEntityMetaDataStore& InStore, TConstArrayView<UE::EntityMetaData::FEntityMetaDataId> InIndices, UE::EntityMetaData::EIssue InIssue)
{
	int32 Count = 0;
	for (const UE::EntityMetaData::FEntityMetaDataId StoreEntityId : InIndices)
	{
		Count += EnumHasAnyFlags(InStore.GetEntityIssues(StoreEntityId), InIssue) ? 1 : 0;
	}
	return Count;
}

/**
 * The mesh component of the child of InPrefab's template whose base name is InChildBaseName, or null. Found again after each save: the save
 * compiles the prefab, which replaces its template (SavePrefab).
 */
static verse::mesh_component* FindTemplateChildMesh(UEntityPrefab& InPrefab, FName InChildBaseName)
{
	UClass* GeneratedClass = InPrefab.GeneratedClass.Get();
	verse::entity* Template = GeneratedClass != nullptr ? GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	verse::entity* Child = Template != nullptr ? UE::EntityMetaData::Tests::GymLookup::FindChildEntity(Template, InChildBaseName) : nullptr;
	return Child != nullptr ? UE::EntityMetaData::Tests::Utils::FindMeshComponent(*Child) : nullptr;
}

/** Sets InProperty of InOutMesh to bInValue as the details panel does, which records the override, then saves InOutPrefab. */
static bool SetBoolAndSave(const FBoolProperty& InProperty, bool bInValue, verse::mesh_component& InOutMesh, UEntityPrefab& InOutPrefab)
{
	UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(InProperty, [&InProperty, &InOutMesh, bInValue]() { InProperty.SetPropertyValue_InContainer(&InOutMesh, bInValue); }, InOutMesh);
	return UE::EntityMetaData::Tests::Utils::SavePrefab(InOutPrefab);
}

/**
 * The records of the template entities of the prefab whose package is InPrefabPackage whose path contains InEntityName, read again first,
 * with OutClass the prefab's class metadata (null when it is not readable).
 */
static TArray<UE::EntityMetaData::FEntityMetaDataId> FindTemplateRecords(const FString& InPrefabPackage, const TCHAR* InEntityName, UEntityClassMetaData& InOutClassMetaData, const UE::EntityMetaData::FEntityClassMetaData*& OutClass)
{
	InOutClassMetaData.InvalidatePackage(FName(*InPrefabPackage));
	OutClass = InOutClassMetaData.FindOrLoad(GetPrefabClassPath(InPrefabPackage));
	return OutClass != nullptr ? FindRecordsUnder(OutClass->Templates, InEntityName) : TArray<UE::EntityMetaData::FEntityMetaDataId>();
}

} // namespace UE::EntityMetaData::Tests::StaleRecord

/**
 * A record that names a type that no longer exists is flagged StaleRecord rather than read as if it did, while a recorded
 * property that was removed or changed type is dropped or converted when the record is read, as loading does, and does not
 * make the record stale.
 *
 * Emulates the changes with runtime redirects on real saved content: the prefab Prefab_FlaggedBase of the gym generated in the test's
 * own folder (PrepareGym), whose own record holds CastShadow (off) on the mesh of its child FlaggedCube. 4 cases:
 *   - CastShadow redirected to a name no property has (the property was removed): the key is dropped, not stale;
 *   - CastShadow redirected to CustomDepthStencilValue (the property changed type, bool to int): the value is converted, not stale;
 *   - the mesh's class redirected to a class in a package that is not on disk (the class was removed): the component is left out, as
 *     loading drops it, not stale;
 *   - the mesh's class redirected to a class that does not exist in a package that is on disk (Prefab_FlaggedBase's own package): the
 *     metadata cannot tell what loading that package gives without loading it: stale.
 * A control read with no redirect is not flagged. Each redirect is removed again before the next case.
 *
 * The cases are read on the value the prefab's template mesh component resolves to, and the property cases are checked against
 * what a component of the template's class reads when it loads the template's saved properties under the same redirect
 * (UStruct::SerializeTaggedProperties).
 */
bool FEntityMetaDataGymReadersTestBase::CheckStaleRecordTypesAndProperties(const FGym& Gym)
{
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	using namespace UE::EntityMetaData::Tests::StaleRecord;

	const FString& MapFilename = Gym.MapFilename;
	const FString FlaggedPrefabPackage = UE::EntityMetaData::Tests::Content::GymPackage(Gym.GymFolder, TEXT("Prefab_FlaggedBase"));
	const FTopLevelAssetPath FlaggedPrefabClassPath = GetPrefabClassPath(FlaggedPrefabPackage);

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);

	const FProperty* CastShadow = UE::EntityMetaData::Rules::FindPropertyByVerseName(*verse::mesh_component::StaticClass(), TEXT("CastShadow"));
	const FProperty* CustomDepthStencilValue = UE::EntityMetaData::Rules::FindPropertyByVerseName(*verse::mesh_component::StaticClass(), TEXT("CustomDepthStencilValue"));
	UTEST_NOT_NULL("mesh_component has CastShadow", CastShadow);
	UTEST_NOT_NULL("mesh_component has CustomDepthStencilValue", CustomDepthStencilValue);
	const UClass* OwnerClass = CastShadow->GetOwnerClass();

	UTEST_FALSE("Control: with no redirect the prefab's record is not stale", IsAnyTemplateStale(FlaggedPrefabPackage, *ClassMetaData));

	ClassMetaData->InvalidatePackage(FName(*FlaggedPrefabPackage));
	const UE::EntityMetaData::FEntityClassMetaData* Class = ClassMetaData->FindOrLoad(FlaggedPrefabClassPath);
	UTEST_NOT_NULL("Prefab_FlaggedBase's metadata is readable", Class);

	// The cases, read on the value the template's mesh component resolves to, the class default standing for a value the record
	// does not hold.
	const FEntityMetaDataComposedComponent* Mesh = FindTemplateMeshComponent(*Class);
	UTEST_NOT_NULL("Prefab_FlaggedBase's composed record has a mesh component", Mesh);
	const FTopLevelAssetPath MeshTypePath(Mesh->ClassPath);
	const FName CastShadowName(TEXT("CastShadow"));
	const FName StencilName(TEXT("CustomDepthStencilValue"));
	const FString CastShadowText = GetComposedMeshValueText(FlaggedPrefabPackage, CastShadowName, *ClassMetaData);
	const FString ControlStencilText = GetComposedMeshValueText(FlaggedPrefabPackage, StencilName, *ClassMetaData);
	const FString DefaultCastShadowText = GetClassDefaultText(MeshTypePath, CastShadowName);
	const FString DefaultStencilText = GetClassDefaultText(MeshTypePath, StencilName);
	AddInfo(FString::Printf(TEXT("Mesh class '%s': CastShadow resolves to '%s' (class default '%s'), CustomDepthStencilValue to '%s' (class default '%s')."), *MeshTypePath.ToString(), *CastShadowText, *DefaultCastShadowText, *ControlStencilText, *DefaultStencilText));
	UTEST_TRUE("Control: the prefab overrides CastShadow, so it resolves to another value than the class default", !CastShadowText.IsEmpty() && CastShadowText != DefaultCastShadowText);

	// The property removed and the property retyped: the metadata holds what a mesh component of the template's class reads when it
	// loads the template's saved properties under the same redirect, and the record is not stale.
	const UObject* TemplateMesh = FindTemplateMeshObject(FlaggedPrefabPackage, MeshTypePath);
	UTEST_NOT_NULL("Prefab_FlaggedBase's template mesh component is found", TemplateMesh);
	{
		const TArray<FCoreRedirect> Redirects = { MakePropertyRedirect(*OwnerClass, CastShadow->GetFName(), FName(TEXT("NoSuchPropertyForStaleRecordTest"))) };
		FCoreRedirects::AddRedirectList(Redirects, RedirectSource);
		const bool bStale = IsAnyTemplateStale(FlaggedPrefabPackage, *ClassMetaData);
		const FString Text = GetComposedMeshValueText(FlaggedPrefabPackage, CastShadowName, *ClassMetaData);
		const FString LoadedText = GetLoadedValueText(*TemplateMesh, CastShadowName);
		FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
		AddInfo(FString::Printf(TEXT("CastShadow redirected to no property: loading reads CastShadow '%s' (class default '%s'), the metadata '%s'."), *LoadedText, *DefaultCastShadowText, *Text));
		TestFalse(TEXT("CastShadow removed: the prefab's record is not stale"), bStale);
		TestEqual(TEXT("CastShadow removed: the metadata holds what loading gives"), Text, LoadedText);
	}
	{
		const TArray<FCoreRedirect> Redirects = { MakePropertyRedirect(*OwnerClass, CastShadow->GetFName(), CustomDepthStencilValue->GetFName()) };
		FCoreRedirects::AddRedirectList(Redirects, RedirectSource);
		const bool bStale = IsAnyTemplateStale(FlaggedPrefabPackage, *ClassMetaData);
		const FString CastShadowAfter = GetComposedMeshValueText(FlaggedPrefabPackage, CastShadowName, *ClassMetaData);
		const FString StencilText = GetComposedMeshValueText(FlaggedPrefabPackage, StencilName, *ClassMetaData);
		const FString LoadedCastShadow = GetLoadedValueText(*TemplateMesh, CastShadowName);
		const FString LoadedStencil = GetLoadedValueText(*TemplateMesh, StencilName);
		FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
		AddInfo(FString::Printf(TEXT("CastShadow redirected to CustomDepthStencilValue: loading reads CastShadow '%s', CustomDepthStencilValue '%s'; the metadata '%s', '%s'."), *LoadedCastShadow, *LoadedStencil, *CastShadowAfter, *StencilText));
		TestFalse(TEXT("CastShadow retyped bool to int: the prefab's record is not stale"), bStale);
		TestEqual(TEXT("CastShadow retyped bool to int: CastShadow holds what loading gives"), CastShadowAfter, LoadedCastShadow);
		// The converted value happens to be the stencil's default here (CastShadow is false): not told apart from a skip
		TestEqual(TEXT("CastShadow retyped bool to int: CustomDepthStencilValue holds what loading gives"), StencilText, LoadedStencil);
	}

	// The mesh class gone (redirected to a class in a package that is not on disk): loading drops the component, silently for the
	// entity, as it drops a component of a deleted Verse class (measured by Parity.VerseClassDeleted), so the metadata leaves it out
	// and the record is not stale.
	{
		const TArray<FCoreRedirect> Redirects = { FCoreRedirect(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(MeshTypePath), FCoreRedirectObjectName(TEXT("/Game/NoSuchPackageForStaleRecordTest.NoSuchClassForStaleRecordTest"))) };
		FCoreRedirects::AddRedirectList(Redirects, RedirectSource);
		const bool bStale = IsAnyTemplateStale(FlaggedPrefabPackage, *ClassMetaData);
		const UE::EntityMetaData::FEntityClassMetaData* Reread = ClassMetaData->FindOrLoad(FlaggedPrefabClassPath);
		const bool bHasMesh = Reread != nullptr && FindTemplateMeshComponent(*Reread) != nullptr;
		FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
		TestNotNull(TEXT("mesh class gone: the prefab's metadata is read"), Reread);
		TestFalse(TEXT("mesh class gone: the prefab's record is not stale"), bStale);
		TestFalse(TEXT("mesh class gone: the mesh component is left out, as loading drops it"), bHasMesh);
	}

	// The mesh class in a package that is on disk but holds no such class loaded: the metadata cannot tell what loading the package
	// gives without loading it, so the record is stale.
	{
		const TArray<FCoreRedirect> Redirects = { FCoreRedirect(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(MeshTypePath), FCoreRedirectObjectName(FString(FlaggedPrefabPackage) + TEXT(".NoSuchClassForStaleRecordTest"))) };
		FCoreRedirects::AddRedirectList(Redirects, RedirectSource);
		const bool bStale = IsAnyTemplateStale(FlaggedPrefabPackage, *ClassMetaData);
		FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
		TestTrue(TEXT("mesh class in a package not loaded: the prefab's record is flagged StaleRecord"), bStale);
	}

	UTEST_FALSE("Control after the redirects are removed: not stale", IsAnyTemplateStale(FlaggedPrefabPackage, *ClassMetaData));
	return true;
}

/**
 * An instance inheriting from a stale prefab level is flagged InheritsStaleRecord, so that asking whether it is usable
 * tells the truth although its own package is fine.
 *
 * Makes Prefab_FlaggedBase's record stale with a runtime class redirect of its mesh component's class to a class that does
 * not exist in a package that is on disk (stale, as in StaleRecord.TypesAndProperties; a class whose package is not on disk
 * is dropped instead), then reads the map of the gym generated in the test's own folder (PrepareGym): the gym's untouched instance
 * of that prefab (Case16_FlaggedUntouched), whose own package names nothing stale, is flagged through what the instance inherits.
 * With the redirect removed, no record of the instance is flagged.
 */
bool FEntityMetaDataGymReadersTestBase::CheckStaleRecordPropagatesToInstances(const FGym& Gym)
{
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	using namespace UE::EntityMetaData::Tests::StaleRecord;
	using UE::EntityMetaData::EIssue;

	const FString& MapFilename = Gym.MapFilename;
	const FString FlaggedPrefabPackage = UE::EntityMetaData::Tests::Content::GymPackage(Gym.GymFolder, TEXT("Prefab_FlaggedBase"));
	const FTopLevelAssetPath FlaggedPrefabClassPath = GetPrefabClassPath(FlaggedPrefabPackage);

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	UWorld* World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = World != nullptr ? UEntityWorldMetaData::Get(World) : nullptr;
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("The gym map has entity metadata", WorldMetaData);
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);

	const FProperty* CastShadow = UE::EntityMetaData::Rules::FindPropertyByVerseName(*verse::mesh_component::StaticClass(), TEXT("CastShadow"));
	UTEST_NOT_NULL("mesh_component has CastShadow", CastShadow);
	ClassMetaData->InvalidatePackage(FName(*FlaggedPrefabPackage));
	const UE::EntityMetaData::FEntityClassMetaData* Class = ClassMetaData->FindOrLoad(FlaggedPrefabClassPath);
	UTEST_NOT_NULL("Prefab_FlaggedBase's metadata is readable", Class);
	const FEntityMetaDataComposedComponent* TemplateMesh = FindTemplateMeshComponent(*Class);
	const FTopLevelAssetPath MeshTypePath = TemplateMesh != nullptr ? TemplateMesh->ClassPath : FTopLevelAssetPath();
	UTEST_TRUE("Prefab_FlaggedBase's record holds CastShadow on a mesh component node", MeshTypePath.IsValid());
	// The mesh class redirected to a class the metadata cannot find while its package is on disk (the metadata would have to load the
	// package): stale. A class whose package is not on disk is dropped instead, as loading drops it (TypesAndProperties).
	const TArray<FCoreRedirect> Redirects = { FCoreRedirect(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(MeshTypePath), FCoreRedirectObjectName(FString(FlaggedPrefabPackage) + TEXT(".NoSuchClassForStaleRecordTest"))) };

	auto Reread = [ClassMetaData, WorldMetaData, &FlaggedPrefabPackage]()
	{
		ClassMetaData->InvalidatePackage(FName(*FlaggedPrefabPackage));
		WorldMetaData->Refresh();
	};

	Reread();
	{
		const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		TArray<UE::EntityMetaData::FEntityMetaDataId> All;
		for (const UE::EntityMetaData::FEntityMetaDataId StoreEntityId : UE::EntityMetaData::Tests::Utils::GetAllEntityIds(Store))
		{
			All.Add(StoreEntityId);
		}
		UTEST_EQUAL("Control: without the redirect no entity inherits a stale record", CountWithIssue(Store, All, EIssue::InheritsStaleRecord), 0);
	}

	FCoreRedirects::AddRedirectList(Redirects, RedirectSource);
	Reread();
	int32 NumUntouched = 0;
	{
		const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		const TArray<UE::EntityMetaData::FEntityMetaDataId> Untouched = FindRecordsUnder(Store, TEXT("Case16_FlaggedUntouched"));
		NumUntouched = Untouched.Num();
		const int32 NumInheriting = CountWithIssue(Store, Untouched, EIssue::InheritsStaleRecord);
		AddInfo(FString::Printf(TEXT("With the redirect: %d of the %d records of Case16_FlaggedUntouched inherit a stale record."), NumInheriting, Untouched.Num()));
		TestTrue("The untouched instance of the stale prefab is flagged InheritsStaleRecord", NumInheriting > 0);
		for (const UE::EntityMetaData::FEntityMetaDataId StoreEntityId : Untouched)
		{
			if (EnumHasAnyFlags(Store.GetEntityIssues(StoreEntityId), EIssue::InheritsStaleRecord))
			{
				TestFalse(FString::Printf(TEXT("'%s' is not usable"), *Store.GetEntityPath(StoreEntityId).ToString()), Store.IsEntityUsable(StoreEntityId));
			}
		}
	}
	FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);

	Reread();
	{
		const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		const TArray<UE::EntityMetaData::FEntityMetaDataId> Untouched = FindRecordsUnder(Store, TEXT("Case16_FlaggedUntouched"));
		UTEST_EQUAL("Control after the redirect is removed: Case16_FlaggedUntouched keeps its records", Untouched.Num(), NumUntouched);
		UTEST_EQUAL("Control after the redirect is removed: the instance no longer inherits a stale record", CountWithIssue(Store, Untouched, EIssue::InheritsStaleRecord), 0);
	}
	return true;
}

/**
 * A level that sets a value its parent level saved while the record rules did not record it is not stale once the rules record it: the
 * parent level's unrecorded saved values (FEntityMetaDataSavedComponentHeader::UnrecordedSavedValues) are the parent level's own, and never
 * read as the derived level's.
 *
 * Written and read through the real save, on the gym generated in the test's own folder (PrepareGym): the chain Prefab_ChainBase ->
 * Prefab_ChainDerived -> Prefab_ChainReAdd, and the mesh (BasicShapes_cube) of their shared child KeepMe. X is a bool of that mesh the
 * rules do not record, or that the test's rules leave out (FindBoolToLeaveUnrecorded).
 *   1. Prefab_ChainDerived sets X on KeepMe's mesh and is saved: its list holds X.
 *   2. The rules start recording X (real rules on BasicShapes_cube, SetExtraRecordedPropertyRules). Prefab_ChainDerived is not saved again.
 *   3. Control: Prefab_ChainDerived's KeepMe is StaleRecord (its package holds X, its record does not).
 *   4. Prefab_ChainReAdd sets X back on its KeepMe and is saved. Its own list is empty, and the level it is written over (a capture of
 *      Prefab_ChainDerived's KeepMe under today's rules) has an empty list too, so the list is not in its bytes.
 *   5. Prefab_ChainReAdd's KeepMe is read over Prefab_ChainDerived's KeepMe as saved, whose list holds X: it is not StaleRecord (it saved
 *      X, its record holds it), and X resolves to the value the template holds after the save.
 * It may still inherit a stale record (InheritsStaleRecord, from Prefab_ChainDerived): not asserted.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataUnrecordedValuesNotInheritedTest, UE_ENTITY_METADATA_MANUAL_TESTS ".StaleRecord.UnrecordedValuesNotInherited", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataUnrecordedValuesNotInheritedTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	using namespace UE::EntityMetaData::Tests::StaleRecord;
	using UE::EntityMetaData::EIssue;

	// The test rules never outlive the test, whatever step it stops at
	ON_SCOPE_EXIT
	{
		UE::EntityMetaData::Tests::GeneratedUtils::SetExtraRecordedPropertyRules(nullptr, NAME_None);
	};

	// Once the rules record X, Prefab_ChainDerived's KeepMe is reported not usable as StaleRecord, and Prefab_ChainReAdd's KeepMe, read over
	// it, as InheritsStaleRecord: once each, when the entity first gets the issue
	AddExpectedMessagePlain(TEXT("is not usable: StaleRecord"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("is not usable: InheritsStaleRecord"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("StaleRecordUnrecordedValuesNotInherited"));
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MapFilename))
	{
		return true;
	}
	const FString& Folder = TestContent.GetPackagePath();
	const FString DerivedPackage = UE::EntityMetaData::Tests::Content::GymPackage(Folder, TEXT("Prefab_ChainDerived"));
	const FString ReAddPackage = UE::EntityMetaData::Tests::Content::GymPackage(Folder, TEXT("Prefab_ChainReAdd"));
	UEntityPrefab* DerivedPrefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(Folder, TEXT("Prefab_ChainDerived")));
	UEntityPrefab* ReAddPrefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(Folder, TEXT("Prefab_ChainReAdd")));
	UTEST_NOT_NULL("Prefab_ChainDerived loaded", DerivedPrefab);
	UTEST_NOT_NULL("Prefab_ChainReAdd loaded", ReAddPrefab);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available", ClassMetaData);

	const FName KeepMeName(TEXT("KeepMe"));
	verse::mesh_component* DerivedMesh = FindTemplateChildMesh(*DerivedPrefab, KeepMeName);
	UTEST_NOT_NULL("Prefab_ChainDerived's KeepMe has a mesh component", DerivedMesh);
	const UClass* MeshClass = DerivedMesh->GetClass();
	const FBoolProperty* X = UE::EntityMetaData::Tests::GeneratedUtils::FindBoolToLeaveUnrecorded(*MeshClass);
	UTEST_NOT_NULL("KeepMe's mesh class has a bool to leave unrecorded", X);
	// The mesh component's rules record X (a collision setting): the test's rules leave it out until step 2
	if (UE::EntityMetaData::Generated::GetRecordedProperties(*MeshClass).Contains(X))
	{
		UE::EntityMetaData::Tests::GeneratedUtils::SetExtraRecordedPropertyRules(MeshClass, NAME_None, X->GetFName());
	}
	UTEST_FALSE("The rules do not record X", UE::EntityMetaData::Generated::GetRecordedProperties(*MeshClass).Contains(X));
	const FName XVerseName = UE::EntityMetaData::Rules::GetVerseNameOfRecordKey(X->GetFName());
	AddInfo(FString::Printf(TEXT("Mesh class '%s', unrecorded bool '%s' (Verse name '%s')."), *MeshClass->GetPathName(), *X->GetName(), *XVerseName.ToString()));
	const bool bInherited = X->GetPropertyValue_InContainer(DerivedMesh);

	// 1. The parent level saves X while the rules do not record it
	UTEST_TRUE("Prefab_ChainDerived set X and was saved", SetBoolAndSave(*X, !bInherited, *DerivedMesh, *DerivedPrefab));

	// 2. The rules record X from now on; Prefab_ChainDerived is not saved again
	UE::EntityMetaData::Tests::GeneratedUtils::SetExtraRecordedPropertyRules(MeshClass, X->GetFName());
	UTEST_TRUE("The rules record X now", UE::EntityMetaData::Generated::GetRecordedProperties(*MeshClass).Contains(X));

	// 3. Control: the parent level saved X without recording it
	{
		const UE::EntityMetaData::FEntityClassMetaData* Class = nullptr;
		const TArray<UE::EntityMetaData::FEntityMetaDataId> KeepMe = FindTemplateRecords(DerivedPackage, TEXT("KeepMe"), *ClassMetaData, Class);
		UTEST_NOT_NULL("Prefab_ChainDerived's template metadata", Class);
		UTEST_TRUE("Prefab_ChainDerived's KeepMe is in its template metadata", !KeepMe.IsEmpty());
		TestTrue(TEXT("Control: Prefab_ChainDerived's KeepMe, which saved X before the rules recorded it, is StaleRecord"), CountWithIssue(Class->Templates, KeepMe, EIssue::StaleRecord) > 0);
	}

	// 4. The derived level sets X under the rules recording it, and is saved
	verse::mesh_component* ReAddMesh = FindTemplateChildMesh(*ReAddPrefab, KeepMeName);
	UTEST_NOT_NULL("Prefab_ChainReAdd's KeepMe has a mesh component", ReAddMesh);
	UTEST_TRUE("Prefab_ChainReAdd set X and was saved", SetBoolAndSave(*X, bInherited, *ReAddMesh, *ReAddPrefab));
	ReAddMesh = FindTemplateChildMesh(*ReAddPrefab, KeepMeName);
	UTEST_NOT_NULL("Prefab_ChainReAdd's KeepMe has a mesh component after the save", ReAddMesh);
	FString ExpectedText;
	X->ExportTextItem_InContainer(ExpectedText, ReAddMesh, nullptr, nullptr, PPF_None);

	// 5. The derived level is read over the parent level as saved: not stale, X as the template holds it
	const UE::EntityMetaData::FEntityClassMetaData* Class = nullptr;
	const TArray<UE::EntityMetaData::FEntityMetaDataId> KeepMe = FindTemplateRecords(ReAddPackage, TEXT("KeepMe"), *ClassMetaData, Class);
	UTEST_NOT_NULL("Prefab_ChainReAdd's template metadata", Class);
	UTEST_TRUE("Prefab_ChainReAdd's KeepMe is in its template metadata", !KeepMe.IsEmpty());
	TestEqual(TEXT("Prefab_ChainReAdd's KeepMe, which saved X while the rules recorded it, is not StaleRecord"), CountWithIssue(Class->Templates, KeepMe, EIssue::StaleRecord), 0);
	int32 NumMeshes = 0;
	for (const UE::EntityMetaData::FEntityMetaDataId StoreEntityId : KeepMe)
	{
		const FEntityMetaDataComposedRecord* Record = Class->Templates.FindComposedRecordIfComposed(StoreEntityId);
		const FEntityMetaDataComposedComponent* Mesh = Record != nullptr ? Record->FindComponentOfKeyType<verse::mesh_component>() : nullptr;
		if (Mesh == nullptr)
		{
			continue;
		}
		++NumMeshes;
		const FProperty* Field = nullptr;
		const void* Value = Mesh->FindPayloadValue(XVerseName, &Field);
		FString Text;
		if (Value != nullptr && Field != nullptr)
		{
			Field->ExportTextItem_Direct(Text, Value, nullptr, nullptr, PPF_None);
		}
		TestEqual(*FString::Printf(TEXT("'%s': X resolves to the value the template holds"), *Class->Templates.GetEntityPath(StoreEntityId).ToString()), Text, ExpectedText);
	}
	TestTrue(TEXT("Prefab_ChainReAdd's KeepMe has a composed mesh component"), NumMeshes > 0);
	return true;
}

namespace UE::EntityMetaData::Tests::TemplateChild
{

/** Declared in this namespace so the test bodies' using-directive picks it up along with everything else here. */
namespace GymLookup = UE::EntityMetaData::Tests::GymLookup;



/**
 * The gym's instances of Prefab_ChainDerived, which derives from Prefab_ChainBase, by base name: Case17_ChainUntouched changes
 * nothing; Case18_ChainRemoveAdd removes the child AddedByDerived and adds a child AddedByInstance of its own.
 *
 * Addressed as a chain of base names from the store's root rather than as an object path, because the gym's names
 * carry a universally unique suffix that changes every time the content is rebuilt.
 */
static const FName ChainUntouchedInstancePath[] = { FName(TEXT("Case17_ChainUntouched")) };
static const FName ChainRemoveAddInstancePath[] = { FName(TEXT("Case18_ChainRemoveAdd")) };

/** An instance of Prefab_ChainReAdd, derived directly from the prefab that removed 'DropMe' (Prefab_ChainDerived). */
static const FName ChainReAddInstancePath[] = { FName(TEXT("Case19_ChainReAdd")) };

/** The child entity of this exact name, or null. For the one step that has a whole name rather than a base name. */
static verse::entity* FindChildByExactName(TNotNull<const verse::entity*> InParent, FName InName)
{
	for (TNonNullPtr<verse::entity> Child : InParent->GetEntities())
	{
		if (Child->GetFName() == InName)
		{
			return Child;
		}
	}

	return nullptr;
}

/**
 * The class default object of a prefab: the template its instances resolve against, so an edit to it is the edit.
 *
 * Fetched afresh every time rather than held. A structural edit is followed by a compile, and the compile builds a
 * new class default object -- a pointer taken before it names an object nothing reads afterwards.
 */
static verse::entity* GetPrefabTemplate(UEntityPrefab& InPrefab)
{
	UClass* GeneratedClass = InPrefab.GeneratedClass.Get();
	return GeneratedClass != nullptr ? GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

/**
 * Adds a child with a transform and a mesh to a prefab's template, then compiles and saves.
 *
 * Metadata pairs a template's entity with an instance's by name, so the name is what the assertions below hold on to
 * -- but the creation path decides it, appending a universally unique suffix to the prefix it is given, exactly as it
 * does for an entity created in the editor. The caller is therefore told the name in OutName rather than choosing it.
 *
 * InExactName overrides that, for the one case that needs a name it cannot ask for; see ReAddChildAndSave. NAME_None
 * leaves the created name alone, which is what every other caller wants.
 *
 * Compiled because a structural edit reaches the generated class through the override system and the compile is
 * where it either takes or is lost, which is the same reason the gym builder compiles after editing a template's
 * child list. Without it a later removal detaches the entity from the template but leaves it outered to the class
 * default object, and the save exports it anyway -- it then contributes its own metadata entries and never goes away.
 */
static bool AddChildToTemplateAndSave(FName InNamePrefix, FName InExactName, const FVector& InLocalOffset, UEntityPrefab& InOutPrefab, FName& OutName)
{
	verse::entity* Template = GetPrefabTemplate(InOutPrefab);
	if (Template == nullptr)
	{
		return false;
	}

	verse::entity* Child = UE::SceneGraphAPI::CreateEntity(Template, verse::entity::StaticClass(), InNamePrefix);
	if (Child == nullptr)
	{
		return false;
	}

	// Renaming has to happen while the entity is new on the template -- the instances that will inherit it can never
	// rename it (UE::SceneGraphUtil::CanRenameEntity).
	if (!InExactName.IsNone() && !UE::SceneGraphUtil::RenameEntity(Child, InExactName.ToString()))
	{
		return false;
	}

	OutName = Child->GetFName();

	if (verse::transform_component* Transform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Child))
	{
		Transform->SetLocalFTransform(FTransform(InLocalOffset));
	}

	// A mesh as well as a transform, so the child has more than one component in its record and a wrong resolution has
	// somewhere to show up besides the transform.
	if (UClass* ShapeClass = LoadClass<verse::mesh_component>(nullptr, TEXT("/VerseEngineAssets/_Verse/VNI/VerseEngineAssets.BasicShapes_cone")))
	{
		UE::SceneGraphAPI::CreateComponent(Child, ShapeClass);
	}

	FKismetEditorUtilities::CompileBlueprint(&InOutPrefab, EBlueprintCompileOptions::SkipSave);
	return SavePrefab(InOutPrefab);
}

/** Adds a child the ordinary way; the name the creation path settled on comes back in OutName. */
static bool AddChildAndSave(FName InNamePrefix, const FVector& InLocalOffset, UEntityPrefab& InOutPrefab, FName& OutName)
{
	return AddChildToTemplateAndSave(InNamePrefix, NAME_None, InLocalOffset, InOutPrefab, OutName);
}

/**
 * Adds a child under a name a base prefab of the chain already used, suffix and all.
 *
 * The collision is the point, and it is the one thing the creation path cannot produce: it appends a suffix of its own,
 * so a child created under the prefix 'DropMe' is a different name from the 'DropMe_...' a base prefab authored and
 * would never meet the removal recorded against it. Nearest-level-wins can only be told apart from a union over the
 * chain when the names are the same one, so the entity is created the ordinary way and then renamed -- the same
 * operation the editor performs when a user renames an entity.
 */
static bool ReAddChildAndSave(FName InExactName, const FVector& InLocalOffset, UEntityPrefab& InOutPrefab)
{
	FName Created = NAME_None;
	return AddChildToTemplateAndSave(GymLookup::BaseNameOf(InExactName), InExactName, InLocalOffset, InOutPrefab, Created) && Created == InExactName;
}

/** Takes the child back off the template, then compiles and saves. See AddChildToTemplateAndSave for why it compiles. */
static bool RemoveChildAndSave(FName InName, UEntityPrefab& InOutPrefab)
{
	verse::entity* Template = GetPrefabTemplate(InOutPrefab);
	if (Template == nullptr)
	{
		return false;
	}

	verse::entity* Child = FindChildByExactName(Template, InName);
	if (Child == nullptr || !UE::SceneGraphAPI::RemoveOwnedEntity(Template, Child))
	{
		return false;
	}

	FKismetEditorUtilities::CompileBlueprint(&InOutPrefab, EBlueprintCompileOptions::SkipSave);
	return SavePrefab(InOutPrefab);
}

/** The hash of a package's file, or empty when there is none. */
static FString HashOfPackageFile(const FString& InPackageName)
{
	FString Filename;
	return FPackageName::DoesPackageExist(InPackageName, &Filename) ? LexToString(FMD5Hash::HashFile(*Filename)) : FString();
}

static FString DescribeChildren(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InNode)
{
	TStringBuilder<256> Out;
	InTree.ForEachChild(InNode, [&InTree, &Out](UE::EntityMetaData::Read::FResolvedEntityId Child)
	{
		if (Out.Len() > 0)
		{
			Out << TEXT(", ");
		}
		Out << InTree.GetName(Child);
		if (!InTree.HasStoreEntity(Child))
		{
			Out << TEXT("[template-only]");
		}
	});

	return Out.Len() > 0 ? FString(Out.ToString()) : FString(TEXT("<none>"));
}

/** Whether the record tree -- what enumeration was driven by before it consulted the templates -- has such a child. */
static bool RecordTreeHasChild(const UE::EntityMetaData::FEntityMetaDataStore& InStore, UE::EntityMetaData::FEntityMetaDataId InParent, FName InBaseName)
{
	return GymLookup::FindChildRecord(InStore, InParent, InBaseName).IsSet();
}

} // namespace UE::EntityMetaData::Tests::TemplateChild

/**
 * A child added to a prefab after a map was saved reaches the map's instances, with no resave of the map.
 *
 * This is the one thing storing overrides cannot do by reading the map harder. A store's record tree is built from the
 * exports its packages hold, so the new child has no record anywhere in this map's store -- the store is not stale
 * about it, it is silent about it, and rescanning the map produces exactly the same records. Loading the map for real
 * would instantiate the child from the class default object all the same, so a reader that enumerates records alone
 * disagrees with the runtime.
 *
 * Both instances under test (Case17_ChainUntouched and Case18_ChainRemoveAdd) are instances of Prefab_ChainDerived, and the
 * child is added to Prefab_ChainBase, the prefab Prefab_ChainDerived derives from: nothing about the child appears in
 * Prefab_ChainDerived's own template either. Expected: both instances enumerate the new child, template-only, with the
 * template's transform and a mesh; once the child is taken off Prefab_ChainBase again, Case17_ChainUntouched no longer
 * enumerates it.
 *
 * The gym is generated in the test's own folder (PrepareGym), so the edit stays there.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataPrefabGainedChildTest, UE_ENTITY_METADATA_MANUAL_TESTS ".PrefabGainedChildAppears", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataPrefabGainedChildTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::TemplateChild;

	// A prefix rather than a name: the creation path appends a unique suffix, so the name only exists once the child
	// does. Everything before the edit therefore asks about the base name, which is all that can be known in advance.
	static const FName AddedChildBaseName(TEXT("AddedAfterSave"));
	static const FVector AddedChildOffset(0.0, 0.0, 777.0);

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("PrefabGainedChildAppears"));
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MapFilename))
	{
		return true;
	}
	const FString GymMapPackage = UE::EntityMetaData::Tests::Content::GymPackage(TestContent.GetPackagePath(), UE::EntityMetaData::Tests::Content::GymMapName);
	const FString MapHashBefore = HashOfPackageFile(GymMapPackage);

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);

	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The gym map loaded", World);

	const UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available to resolve against", ClassMetaData);

	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	const UE::EntityMetaData::FEntityMetaDataId UntouchedStoreEntityId = GymLookup::FindRecord(Store, ChainUntouchedInstancePath);
	const UE::EntityMetaData::FEntityMetaDataId RemoveAddStoreEntityId = GymLookup::FindRecord(Store, ChainRemoveAddInstancePath);
	UTEST_TRUE("The untouched chain instance is in the metadata", UntouchedStoreEntityId.IsSet());
	UTEST_TRUE("The chain instance that removed a child is in the metadata", RemoveAddStoreEntityId.IsSet());
	AddInfo(FString::Printf(TEXT("'%s' is '%s'."), *GymLookup::DescribeBaseNamePath(ChainUntouchedInstancePath), *Store.GetEntityPath(UntouchedStoreEntityId).ToString()));

	const int32 NumRecordsBefore = Store.Num();

	// Before the edit, from both sides: the child is in no record and in no template, so nothing can produce it.
	TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const Read::FResolvedEntityId Untouched = Tree->FindByStoreEntity(UntouchedStoreEntityId);
	AddInfo(FString::Printf(TEXT("Before the prefab edit, Case17 resolves children: %s"), *DescribeChildren(*Tree, Untouched)));
	UTEST_FALSE("Before the edit no level provides the child", GymLookup::FindResolvedChild(*Tree, Untouched, AddedChildBaseName).IsSet());
	UTEST_FALSE("Before the edit the record tree has no such child either", RecordTreeHasChild(Store, UntouchedStoreEntityId, AddedChildBaseName));

	UEntityPrefab* Prefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(TestContent.GetPackagePath(), TEXT("Prefab_ChainBase")));
	UTEST_NOT_NULL("The base of the chain loaded", Prefab);

	// The name the creation path settled on, which is what the path assertion below has to expect.
	FName AddedChildName = NAME_None;

	UTEST_TRUE("A child was added to the base prefab's template and the prefab saved", AddChildAndSave(AddedChildBaseName, AddedChildOffset, *Prefab, AddedChildName));
	UTEST_EQUAL("The added child carries the base name it was authored under", GymLookup::BaseNameOf(AddedChildName), AddedChildBaseName);
	AddInfo(FString::Printf(TEXT("The child added to the template is named '%s'."), *AddedChildName.ToString()));

	// Saving the prefab drops its class metadata, so the next resolution rereads it. Nothing resaved the map, and the
	// map's records are the same records they were.
	const UE::EntityMetaData::FEntityMetaDataId InstanceIndices[] = { UntouchedStoreEntityId, RemoveAddStoreEntityId };
	Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);

	for (int32 Which = 0; Which < UE_ARRAY_COUNT(InstanceIndices); ++Which)
	{
		const FString InstancePath = Store.GetEntityPath(InstanceIndices[Which]).ToString();

		const Read::FResolvedEntityId Resolved = Tree->FindByStoreEntity(InstanceIndices[Which]);
		AddInfo(FString::Printf(TEXT("After the prefab edit, '%s' resolves children: %s"), *InstancePath, *DescribeChildren(*Tree, Resolved)));

		const Read::FResolvedEntityId Added = GymLookup::FindResolvedChild(*Tree, Resolved, AddedChildBaseName);
		if (!Added.IsSet())
		{
			AddError(FString::Printf(TEXT("'%s' does not enumerate the child the prefab gained."), *InstancePath));
			continue;
		}

		if (Tree->HasStoreEntity(Added))
		{
			AddError(FString::Printf(TEXT("'%s': the gained child has a record, so something materialised it."), *InstancePath));
		}

		const FString ExpectedPath = InstancePath + TEXT(".") + AddedChildName.ToString();
		const FString ResolvedPath = Tree->GetPath(Added).ToString();
		if (ResolvedPath != ExpectedPath)
		{
			AddError(FString::Printf(TEXT("The gained child is named '%s', expected '%s'."), *ResolvedPath, *ExpectedPath));
		}

		// Its values come from the template that provided it, which is the whole point of resolving it rather than
		// merely reporting that something is missing.
		FTransform Transform;
		if (!UE::EntityMetaData::Tests::Utils::ResolveLocalTransform(*Tree, Added, Transform))
		{
			AddError(FString::Printf(TEXT("'%s': the gained child resolves no transform."), *InstancePath));
		}
		else if (!Transform.GetLocation().Equals(AddedChildOffset))
		{
			AddError(FString::Printf(TEXT("'%s': the gained child resolves %s, expected the template's %s."), *InstancePath, *Transform.GetLocation().ToString(), *AddedChildOffset.ToString()));
		}

		if (UE::EntityMetaData::Tests::Utils::ResolveMeshPath(*Tree, Added).IsNull())
		{
			AddError(FString::Printf(TEXT("'%s': the gained child resolves no mesh path."), *InstancePath));
		}
	}

	UTEST_EQUAL("Nothing was materialised into the store", Store.Num(), NumRecordsBefore);
	UTEST_EQUAL("The map was not resaved", HashOfPackageFile(GymMapPackage), MapHashBefore);

	// Taking it off the template again has to be just as visible, or the resolution is reading something cached
	// rather than the template as it now is.
	UTEST_TRUE("The child was taken off the template again and the prefab saved", RemoveChildAndSave(AddedChildName, *Prefab));

	Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const Read::FResolvedEntityId Restored = Tree->FindByStoreEntity(UntouchedStoreEntityId);
	AddInfo(FString::Printf(TEXT("After the prefab was restored, Case17 resolves children: %s"), *DescribeChildren(*Tree, Restored)));
	UTEST_FALSE("The child is gone from the resolved tree once the prefab no longer has it", GymLookup::FindResolvedChild(*Tree, Restored, AddedChildBaseName).IsSet());

	return true;
}

/**
 * A child a middle level removed, re-added by a level nearer the instance, is present again.
 *
 * This is the case that makes enumeration's rule different from GetComposedRemovedSubObjects. Prefab_ChainBase
 * authors 'DropMe', Prefab_ChainDerived removes it, and Prefab_ChainReAdd -- derived from ChainDerived -- gains a
 * child of the same name after the map was saved. One level can never state both halves: the writer compares against
 * its own archetype, so a level that has a child named X emits no removal for X and therefore no "un-remove" either
 * (entity::GetPackageStructuredMetadata). A union over the chain still says 'DropMe' was removed, and that union is
 * deliberately left saying so -- it answers "what did any level remove", which is a different question. Enumeration
 * has to take the nearest level that mentions the name and stop there.
 *
 * The contrast is asserted directly: the union reports the removal throughout, and the child is enumerated anyway.
 * Instances of ChainDerived must not see it, because the level that re-added it is a derived level of theirs.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataReAddedChildTest, UE_ENTITY_METADATA_MANUAL_TESTS ".RemovedChildReAddedByNearerLevel", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataReAddedChildTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::TemplateChild;

	// The base name only. The whole name -- suffix included -- is whatever Prefab_ChainBase's build gave the child, and
	// the removal Prefab_ChainDerived recorded names that, so it has to be read out of the content rather than written
	// down here.
	static const FName ReAddedBaseName(TEXT("DropMe"));
	static const FVector ReAddedOffset(0.0, 0.0, 555.0);

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("RemovedChildReAddedByNearerLevel"));
	FString MapFilename;
	if (!UE::EntityMetaData::Tests::Content::PrepareGym(*this, TestContent.GetPackagePath(), MapFilename))
	{
		return true;
	}

	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);

	UWorld* World = GEditor != nullptr ? GEditor->GetEditorWorldContext().World() : nullptr;
	UTEST_NOT_NULL("The gym map loaded", World);

	const UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("The gym world has entity metadata", WorldMetaData);

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata is available to resolve against", ClassMetaData);

	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

	const UE::EntityMetaData::FEntityMetaDataId ReAddStoreEntityId = GymLookup::FindRecord(Store, ChainReAddInstancePath);
	const UE::EntityMetaData::FEntityMetaDataId UntouchedStoreEntityId = GymLookup::FindRecord(Store, ChainUntouchedInstancePath);
	UTEST_TRUE("The instance of the deepest level of the chain is in the metadata", ReAddStoreEntityId.IsSet());
	UTEST_TRUE("The untouched chain instance is in the metadata", UntouchedStoreEntityId.IsSet());

	// The middle level's removal is in force to begin with, and the union query says so throughout this test. It is
	// also where the removed child's whole name comes from: re-adding under any other name would test nothing, since
	// the rule under test only applies when the two levels name the same child.
	TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	Read::Private::FComposedRemovedSubObjects Removed;
	Read::Private::GetComposedRemovedSubObjects(*Tree, Tree->FindByStoreEntity(ReAddStoreEntityId), Removed);

	FName ReAddedName = NAME_None;
	for (const FName RemovedName : Removed.EntityNames)
	{
		if (GymLookup::BaseNameOf(RemovedName) == ReAddedBaseName)
		{
			ReAddedName = RemovedName;
			break;
		}
	}

	UTEST_TRUE("Some level of the chain removed the child", !ReAddedName.IsNone());
	AddInfo(FString::Printf(TEXT("The name the middle level removed is '%s'."), *ReAddedName.ToString()));

	const Read::FResolvedEntityId Before = Tree->FindByStoreEntity(ReAddStoreEntityId);
	AddInfo(FString::Printf(TEXT("Before the re-add, Case19 resolves children: %s"), *DescribeChildren(*Tree, Before)));
	UTEST_FALSE("Before the re-add the removal is what decides the child", GymLookup::FindResolvedChild(*Tree, Before, ReAddedBaseName).IsSet());

	UEntityPrefab* Prefab = LoadObject<UEntityPrefab>(nullptr, *UE::EntityMetaData::Tests::Content::GymPrefabPath(TestContent.GetPackagePath(), TEXT("Prefab_ChainReAdd")));
	UTEST_NOT_NULL("The nearest level of the chain loaded", Prefab);

	UTEST_TRUE("The removed name was re-added on the nearest level and the prefab saved", ReAddChildAndSave(ReAddedName, ReAddedOffset, *Prefab));

	Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const Read::FResolvedEntityId After = Tree->FindByStoreEntity(ReAddStoreEntityId);
	AddInfo(FString::Printf(TEXT("After the re-add, Case19 resolves children: %s"), *DescribeChildren(*Tree, After)));

	const Read::FResolvedEntityId ReAdded = GymLookup::FindResolvedChild(*Tree, After, ReAddedBaseName);
	if (!ReAdded.IsSet())
	{
		AddError(TEXT("The nearest level's child did not beat the middle level's removal."));
	}
	else
	{
		if (Tree->HasStoreEntity(ReAdded))
		{
			AddError(TEXT("The re-added child has a record, so something materialised it."));
		}

		// The whole name, not just the base name: the nearest level's child only beats the removal because it is the
		// same name the removal records, and a match on the readable part alone would not have shown that.
		if (Tree->GetName(ReAdded) != ReAddedName)
		{
			AddError(FString::Printf(TEXT("The enumerated child is '%s', expected the removed name '%s'."), *Tree->GetName(ReAdded).ToString(), *ReAddedName.ToString()));
		}

		// Resolved from the level that re-added it rather than from the base that originally authored the name: the
		// base's 'DropMe' sits at (0, 100, 0), so the offset says which level answered.
		FTransform Transform;
		if (!UE::EntityMetaData::Tests::Utils::ResolveLocalTransform(*Tree, ReAdded, Transform))
		{
			AddError(TEXT("The re-added child resolves no transform."));
		}
		else if (!Transform.GetLocation().Equals(ReAddedOffset))
		{
			AddError(FString::Printf(TEXT("The re-added child resolves %s, expected the re-adding level's %s."), *Transform.GetLocation().ToString(), *ReAddedOffset.ToString()));
		}
	}

	// Left saying what it always said. Enumeration stops at the nearest level with an opinion; this reports every
	// level that ever had one, which the outliner wants in order to draw what a prefab deleted.
	Read::Private::GetComposedRemovedSubObjects(*Tree, After, Removed);
	UTEST_TRUE("The union over the chain still reports the middle level's removal", Removed.EntityNames.Contains(ReAddedName));

	// The level that re-added it is a derived level of these, so nothing about them changed.
	const Read::FResolvedEntityId Untouched = Tree->FindByStoreEntity(UntouchedStoreEntityId);
	AddInfo(FString::Printf(TEXT("After the re-add, Case17 resolves children: %s"), *DescribeChildren(*Tree, Untouched)));
	UTEST_FALSE("An instance of the level that removed the child does not see the re-add at a derived level", GymLookup::FindResolvedChild(*Tree, Untouched, ReAddedBaseName).IsSet());

	UTEST_TRUE("The re-added child was taken off the template again and the prefab saved", RemoveChildAndSave(ReAddedName, *Prefab));

	Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
	const Read::FResolvedEntityId Restored = Tree->FindByStoreEntity(ReAddStoreEntityId);
	AddInfo(FString::Printf(TEXT("After the re-add was taken back out, Case19 resolves children: %s"), *DescribeChildren(*Tree, Restored)));
	UTEST_FALSE("The removal decides the child again once the re-add is gone", GymLookup::FindResolvedChild(*Tree, Restored, ReAddedBaseName).IsSet());

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
