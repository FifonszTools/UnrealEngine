// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Algo/Find.h"
#include "AssetHeaderPatcher.h"
#include "Editor.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "EntityMetaDataPackageScan.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "LevelEntity.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "MeshEntityComponent.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SceneGraphUtil.h"
#include "TransformEntityComponent.h"
#include "UObject/CoreRedirects.h"
#include "UObject/CoreRedirects/CoreRedirectsContext.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Assets/AssetTypes.h"
#include "Assets/VerseMaterialReflection.h"
#include "AssetToolsModule.h"
#include "Colors/VerseColor.h"
#include "EntityWorldMetaData.h"
#include "HAL/IConsoleManager.h"
#include "IAssetTools.h"
#include "ISolarisModule.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialExpressionVectorParameter.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "MetaData/MeshMaterialSlots.h"
#include "ObjectTools.h"
#include "SolBuildResults.h"
#include "SolarisLoadCompilerModule.h"
#include "UObject/OverridableManager.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"

/*
 * Class redirects other than a plain rename, against loading: an instance-only class redirect (InstanceOnly=true in ActiveClassRedirects),
 * the same registered as removed, a class redirect with value changes that rename the objects of that class (OldSubobjName / NewSubobjName),
 * with and without a new class, and a package redirect moving the package of a class. Each redirect is registered at runtime, the content
 * is read by metadata and loaded, and the redirect is dropped at the end. Two levels:
 * - a prefab's class default level: a copy of the truck prefab the test makes (MakeTruckPrefab), made by the asset header patcher and
 *   loaded fresh with the redirect registered; the copy's root components and its template children are compared;
 * - an instance level: an entity placed in a map.
 * The entity class kinds also redirect the truck prefab's class itself, on an instance of the prefab placed in a map. The prefab, its
 * copies and the maps are deleted at the end.
 */
namespace UE::EntityMetaData::Tests::ClassRedirectKinds
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using namespace UE::EntityMetaData;

static const TCHAR* const RedirectSource = TEXT("EntityMetaDataClassRedirectKindsTest");
static const TCHAR* const RenamedComponentName = TEXT("emr_body");
static constexpr int64 MapSortPriority = 6;

enum class EKind
{
	/** No redirect: the control. */
	None,
	/** Type_Class | Category_InstanceOnly, mesh class A -> mesh class B. */
	InstanceOnly,
	/** Type_Class | Category_InstanceOnly | Category_Removed, mesh class A. */
	InstanceOnlyRemoved,
	/** Type_Class A -> A with a value change renaming the mesh component's object. */
	ValueRename,
	/** Type_Class A -> B with a value change renaming the mesh component's object. */
	ValueRenameNewClass,
	/** Type_Package: the package of mesh class A moved (the content names an old package, redirected to A's). */
	PackageMoved,
	/** Type_Class | Category_InstanceOnly, the truck prefab's class -> entity, on an instance of the prefab placed in a map. */
	InstanceOnlyEntityClass,
	/** Type_Class | Category_InstanceOnly | Category_Removed, the truck prefab's class, on an instance of the prefab placed in a map. */
	InstanceOnlyEntityClassRemoved,
	/**
	 * Type_Class | Category_InstanceOnly | Category_Removed, mesh class A, on an instance of a copy of the truck prefab placed in a map that
	 * modifies the mesh component the prefab added (RunModifiedInstanceLevel).
	 */
	InstanceOnlyRemovedModified,
	/**
	 * Type_Class entity -> entity with a value change that removes the template child CRK_Cab (new name empty), on an instance of a prefab
	 * whose template holds CRK_Cab with a child CRK_Seat, the instance overriding a value on CRK_Seat (RunEntityExportLevel).
	 */
	EntityValueRemove,
	/** The same with a value change that renames CRK_Cab to CRK_Cab2 (RunEntityExportLevel). */
	EntityValueRename,
	/**
	 * Type_Class A -> A with a value change renaming the mesh component's object, on an instance of a copy of the truck prefab placed in a
	 * map that changes nothing, so the instance's level changes nothing: its record, written because the map creates the instance, holds no
	 * components delta, and its package saves no component class (RunRecordLessInstanceLevel).
	 */
	RecordLessComponentRename,
	/**
	 * Type_Class of a prefab CRK_Inner -> itself with a value change renaming Inner_1, an instance of CRK_Inner in the template of a prefab
	 * CRK_Outer, read under an instance of CRK_Outer placed in a map that saves nothing of its Inner_1 (RunNearerLevelRenamedOnLoad).
	 */
	NearerLevelRenamedOnLoad,
	/**
	 * Type_Class of a prefab CRK_Car -> itself with a value change renaming CRK_Car_1, an instance of CRK_Car placed in a map, read with a
	 * template-only child of CRK_Car_1 (RunInstanceRenamedOnLoad).
	 */
	InstanceValueRename,
};

struct FKindName
{
	EKind Kind;
	const TCHAR* Name;
};

static const FKindName KindNames[] = { { EKind::None, TEXT("None") }, { EKind::InstanceOnly, TEXT("InstanceOnly") }, { EKind::InstanceOnlyRemoved, TEXT("InstanceOnlyRemoved") }, { EKind::ValueRename, TEXT("ValueRename") }, { EKind::ValueRenameNewClass, TEXT("ValueRenameNewClass") }, { EKind::PackageMoved, TEXT("PackageMoved") }, { EKind::InstanceOnlyEntityClass, TEXT("InstanceOnlyEntityClass") }, { EKind::InstanceOnlyEntityClassRemoved, TEXT("InstanceOnlyEntityClassRemoved") }, { EKind::InstanceOnlyRemovedModified, TEXT("InstanceOnlyRemovedModified") }, { EKind::EntityValueRemove, TEXT("EntityValueRemove") }, { EKind::EntityValueRename, TEXT("EntityValueRename") }, { EKind::RecordLessComponentRename, TEXT("RecordLessComponentRename") }, { EKind::NearerLevelRenamedOnLoad, TEXT("NearerLevelRenamedOnLoad") }, { EKind::InstanceValueRename, TEXT("InstanceValueRename") } };

/** The old package PackageMoved content names for mesh class A's package. */
static FString GetMovedPackageName(const UClass& InMeshClass)
{
	return InMeshClass.GetOutermost()->GetName() + TEXT("Moved");
}

/** The redirects of a kind, for mesh class InA, mesh class InB and the mesh component's object name. */
static TArray<FCoreRedirect> MakeRedirects(EKind InKind, const UClass& InA, const UClass& InB, FName InComponentName)
{
	TArray<FCoreRedirect> Redirects;
	const FString APath = InA.GetPathName();
	const FString BPath = InB.GetPathName();
	switch (InKind)
	{
	case EKind::None:
	case EKind::InstanceOnlyEntityClass:
	case EKind::InstanceOnlyEntityClassRemoved:
	case EKind::EntityValueRemove:
	case EKind::EntityValueRename:
	case EKind::NearerLevelRenamedOnLoad:
	case EKind::InstanceValueRename:
		break;
	case EKind::InstanceOnly:
		Redirects.Emplace(ECoreRedirectFlags::Type_Class | ECoreRedirectFlags::Category_InstanceOnly, APath, BPath);
		break;
	case EKind::InstanceOnlyRemoved:
	case EKind::InstanceOnlyRemovedModified:
		// As LinkerLoad.cpp registers an instance-only ActiveClassRedirects entry without a new class name
		Redirects.Emplace(ECoreRedirectFlags::Type_Class | ECoreRedirectFlags::Category_InstanceOnly | ECoreRedirectFlags::Category_Removed, APath, FName(NAME_None).ToString());
		break;
	case EKind::ValueRename:
	case EKind::RecordLessComponentRename:
		Redirects.Emplace_GetRef(ECoreRedirectFlags::Type_Class, APath, APath).ValueChanges.Add(InComponentName.ToString(), RenamedComponentName);
		break;
	case EKind::ValueRenameNewClass:
		Redirects.Emplace_GetRef(ECoreRedirectFlags::Type_Class, APath, BPath).ValueChanges.Add(InComponentName.ToString(), RenamedComponentName);
		break;
	case EKind::PackageMoved:
		Redirects.Emplace(ECoreRedirectFlags::Type_Package, GetMovedPackageName(InA), InA.GetOutermost()->GetName());
		break;
	}
	return Redirects;
}

/**
 * Registers redirects for the scope in a copy of the global redirects made this thread's (loading and reading run on this thread), dropped
 * at the end: a redirect with value changes cannot be removed (FCoreRedirects::RemoveRedirectList refuses it). The mirrored property
 * redirects and the class lookups are refreshed both ways.
 */
struct FScopedRedirects
{
	TOptional<FScopeCoreRedirectsContext> Context;

	explicit FScopedRedirects(const TArray<FCoreRedirect>& InRedirects)
	{
		Context.Emplace(FCoreRedirectsContext::GetGlobalContext());
		if (!InRedirects.IsEmpty())
		{
			FCoreRedirects::AddRedirectList(InRedirects, RedirectSource);
		}
		UE::EntityMetaData::Generated::RefreshMirroredPropertyRedirects();
	}

	~FScopedRedirects()
	{
		Context.Reset();
		UE::EntityMetaData::Generated::RefreshMirroredPropertyRedirects();
	}
};

/** What one entity is made of, as loading or metadata gives it. */
struct FObserved
{
	/** The entity's class. */
	FString ClassPath;

	/** "name=class" per component, sorted. */
	FString Components;

	/** The mesh visualization's sort priority, or "<none>" without a mesh component. */
	FString SortPriority;

	/** Metadata only: the visualization reader's status and the entity's issues. */
	Read::EReadStatus Status = Read::EReadStatus::NotPresent;
	EIssue Issues = EIssue::None;

	FString ToString() const
	{
		return FString::Printf(TEXT("class %s, components [%s], sort priority %s"), *ClassPath, *Components, *SortPriority);
	}
};

static FObserved ObserveLive(const verse::entity& InEntity)
{
	FObserved Observed;
	Observed.ClassPath = FTopLevelAssetPath(InEntity.GetClass()).ToString();
	TArray<FString> Lines;
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		Lines.Add(Component->GetName() + TEXT("=") + FTopLevelAssetPath(Component->GetClass()).ToString());
	}
	Lines.Sort();
	Observed.Components = FString::Join(Lines, TEXT(", "));
	Observed.SortPriority = TEXT("<none>");
	if (const verse::mesh_component* Mesh = UE::EntityMetaData::Tests::Utils::FindMeshComponent(InEntity))
	{
		FEntityMetaDataMeshComponentValues Live;
		UE::EntityMetaData::Read::ReadLiveMeshComponentValues(*Mesh, Live);
		Observed.SortPriority = FString::Printf(TEXT("%lld"), Live.TranslucencySortPriority);
	}
	return Observed;
}

static FObserved ObserveRecord(const FEntityMetaDataComposedRecord* InComposed, const FEntityMetaDataSavedRecord* InSaved, EIssue InIssues)
{
	FObserved Observed;
	Observed.SortPriority = TEXT("<none>");
	FEntityMetaDataMeshComponentValues Fragment;
	// Without a composed record, the read gives what every reader gives for none (Read::Private::PrepareRecordToRead)
	Read::FReadResult Prepared;
	Prepared.Issues = InIssues;
	const FEntityMetaDataComposedRecord* Record = Read::Private::PrepareRecordToRead(InComposed, Prepared);
	const Read::FReadResult Read = Record != nullptr ? Read::Private::ReadComponentValues(*Record, InIssues, Fragment) : Prepared;
	Observed.Status = Read.Status;
	Observed.Issues = Read.Issues;
	if (InComposed == nullptr)
	{
		Observed.Components = TEXT("<no record>");
		return Observed;
	}
	Observed.ClassPath = InSaved != nullptr ? InSaved->ClassPath.ToString() : FString(TEXT("<no saved record>"));
	TArray<TPair<FName, FTopLevelAssetPath>> Composed;
	Read::GetComponentClasses(*InComposed, Composed);
	TArray<FString> Lines;
	for (const TPair<FName, FTopLevelAssetPath>& Pair : Composed)
	{
		Lines.Add(Pair.Key.ToString() + TEXT("=") + Pair.Value.ToString());
	}
	Lines.Sort();
	Observed.Components = FString::Join(Lines, TEXT(", "));
	if (Read.HasOutput())
	{
		Observed.SortPriority = FString::Printf(TEXT("%lld"), Fragment.TranslucencySortPriority);
	}
	return Observed;
}

/** What metadata gives, by path, for the entity at InRootPath and every entity below it in a composed store. */
static TMap<FString, FObserved> ObserveSubtree(const FEntityMetaDataStore& InStore, UEntityClassMetaData* InClassMetaData, const FString& InRootPath)
{
	TMap<FString, FObserved> Observed;
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(InStore, InClassMetaData);
	Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Resolved, int32)
	{
		const FString Path = Tree->GetPath(Resolved).ToString();
		if (Path == InRootPath || Path.StartsWith(InRootPath + TEXT(".")))
		{
			FEntityMetaDataMeshComponentValues Fragment;
			const Read::FReadResult Read = Read::ReadComponentValues(*Tree, Resolved, Fragment);
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			Observed.Add(Path, ObserveRecord(Read::FindComposedRecord(*Tree, Resolved), Tree->HasStoreEntity(Resolved) ? InStore.FindMetadata<FEntityMetaDataSavedRecord>(Tree->GetStoreEntityId(Resolved)) : nullptr, Read.Issues));
		}
	});
	return Observed;
}

/** A store of the map's metadata, scanned and composed now; the scan failing fails InTest. */
static void ScanAndCompose(FAutomationTestBase& InTest, const FString& InMapFile, const FString& InMapPath, UEntityClassMetaData* InClassMetaData, FEntityMetaDataStore& OutStore)
{
	FScanOptions Options;
	Options.ClassProvider = InClassMetaData;
	InTest.TestTrue(TEXT("The map's metadata read"), ScanPackageMetaData(InMapFile, FName(*InMapPath), Options, OutStore));
	Compose::ComposeDirtyEntities(InClassMetaData, OutStore);
}

/**
 * InOutEarlier, a store scanned and composed before the redirects were registered, composed again now with nothing marked dirty: the redirects
 * change what composing reads (Generated::GetRecordReadRevision), so the compose is a full one and gives what a store scanned and composed
 * now gives (InFresh), entity by entity.
 */
static void CompareEarlierStore(FAutomationTestBase& InTest, const FString& InWhat, UEntityClassMetaData* InClassMetaData, const FString& InRootPath, const TMap<FString, FObserved>& InFresh, FEntityMetaDataStore& InOutEarlier)
{
	Compose::ComposeDirtyEntities(InClassMetaData, InOutEarlier);
	const TMap<FString, FObserved> Again = ObserveSubtree(InOutEarlier, InClassMetaData, InRootPath);
	InTest.TestEqual(*FString::Printf(TEXT("%s: a store composed before the redirects lists, composed again, the entities a fresh store lists"), *InWhat), Again.Num(), InFresh.Num());
	for (const TPair<FString, FObserved>& Pair : InFresh)
	{
		const FObserved* Other = Again.Find(Pair.Key);
		const bool bSame = Other != nullptr && Other->ClassPath == Pair.Value.ClassPath && Other->Components == Pair.Value.Components && Other->SortPriority == Pair.Value.SortPriority && Other->Status == Pair.Value.Status && Other->Issues == Pair.Value.Issues;
		if (!bSame)
		{
			InTest.AddInfo(FString::Printf(TEXT("%s, %s: fresh %s (%s, issues %s); composed again %s"), *InWhat, *FSoftObjectPath(Pair.Key).GetSubPathString(), *Pair.Value.ToString(), LexToString(Pair.Value.Status), *LexToString(Pair.Value.Issues), Other != nullptr ? *FString::Printf(TEXT("%s (%s, issues %s)"), *Other->ToString(), LexToString(Other->Status), *LexToString(Other->Issues)) : TEXT("<not listed>")));
		}
		InTest.TestTrue(*FString::Printf(TEXT("%s, %s: a store composed before the redirects reads, composed again, what a fresh store reads"), *InWhat, *FSoftObjectPath(Pair.Key).GetSubPathString()), bSame);
	}
}

/**
 * InOutEarlier, a store scanned and composed before the redirects were registered, composed again now: for a kind composing follows at the
 * next scan only, it still reads what it read before the redirects (InBefore), entity by entity. Pinned, so that the test fails when compose
 * starts following these kinds without a new scan.
 */
static void PinEarlierStoreUnchanged(FAutomationTestBase& InTest, const FString& InWhat, UEntityClassMetaData* InClassMetaData, const FString& InRootPath, const TMap<FString, FObserved>& InBefore, FEntityMetaDataStore& InOutEarlier)
{
	Compose::ComposeDirtyEntities(InClassMetaData, InOutEarlier);
	const TMap<FString, FObserved> Again = ObserveSubtree(InOutEarlier, InClassMetaData, InRootPath);
	InTest.TestEqual(*FString::Printf(TEXT("%s: a store composed before the redirects lists, composed again, the entities it listed before them"), *InWhat), Again.Num(), InBefore.Num());
	for (const TPair<FString, FObserved>& Pair : InBefore)
	{
		const FObserved* Other = Again.Find(Pair.Key);
		const bool bSame = Other != nullptr && Other->ClassPath == Pair.Value.ClassPath && Other->Components == Pair.Value.Components && Other->SortPriority == Pair.Value.SortPriority && Other->Status == Pair.Value.Status && Other->Issues == Pair.Value.Issues;
		InTest.TestTrue(*FString::Printf(TEXT("%s, %s: a store composed before the redirects still reads, composed again, what it read before them (pinned: composing follows this kind at the next scan only)"), *InWhat, *FSoftObjectPath(Pair.Key).GetSubPathString()), bSame);
	}
}

/** Whether loading renames the mesh component under a kind: metadata does not follow the rename, it flags the entity NotRepresentable. */
static bool IsGuardedKind(EKind InKind)
{
	return InKind == EKind::ValueRename || InKind == EKind::ValueRenameNewClass;
}

/**
 * Compares what metadata gives for one entity with what loading gives. Guarded (the entity holding the component loading renames under a
 * guarded kind): metadata reads Unavailable with NotRepresentable. Otherwise: the same components (names and classes) and the same sort
 * priority, and no NotRepresentable.
 */
static void CompareWithLoading(FAutomationTestBase& InTest, const FString& InWhat, const FObserved& InMetaData, const FObserved& InLoading, bool bInGuarded)
{
	const bool bReadsGuarded = InMetaData.Status == Read::EReadStatus::Unavailable && EnumHasAnyFlags(InMetaData.Issues, EIssue::NotRepresentable);
	const bool bSame = InMetaData.ClassPath == InLoading.ClassPath && InMetaData.Components == InLoading.Components && InMetaData.SortPriority == InLoading.SortPriority;
	InTest.AddInfo(FString::Printf(TEXT("%s: loading %s; metadata %s (%s, issues %s)%s"), *InWhat, *InLoading.ToString(), *InMetaData.ToString(), LexToString(InMetaData.Status), *LexToString(InMetaData.Issues), bReadsGuarded ? TEXT(" -- guarded") : bSame ? TEXT("") : TEXT(" -- DIFFERS")));
	if (bInGuarded)
	{
		InTest.TestTrue(*FString::Printf(TEXT("%s: metadata reads Unavailable (NotRepresentable)"), *InWhat), bReadsGuarded);
	}
	else
	{
		InTest.TestTrue(*FString::Printf(TEXT("%s: metadata matches loading"), *InWhat), bSame && !EnumHasAnyFlags(InMetaData.Issues, EIssue::NotRepresentable));
	}
}

/** The class of the loaded component of that name, or null. */
static const UClass* FindLiveComponentClass(const verse::entity& InEntity, FName InName)
{
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		if (Component->GetFName() == InName)
		{
			return Component->GetClass();
		}
	}
	return nullptr;
}

/**
 * Pins what loading does with the entity holding the mesh component of class InA named InComponentName, so that a redirect loading did not apply
 * cannot pass for one metadata agrees with.
 */
static void PinLoading(FAutomationTestBase& InTest, EKind InKind, const FString& InWhat, const verse::entity& InLoaded, FName InComponentName, const UClass& InA, const UClass& InB)
{
	const UClass* Original = FindLiveComponentClass(InLoaded, InComponentName);
	const UClass* Renamed = FindLiveComponentClass(InLoaded, RenamedComponentName);
	switch (InKind)
	{
	case EKind::None:
	case EKind::PackageMoved:
		InTest.TestTrue(*FString::Printf(TEXT("%s: loading keeps the component, of class A"), *InWhat), Original == &InA);
		break;
	case EKind::InstanceOnly:
		InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates the component of class B"), *InWhat), Original == &InB);
		break;
	case EKind::InstanceOnlyRemoved:
		InTest.TestTrue(*FString::Printf(TEXT("%s: loading drops the component"), *InWhat), Original == nullptr && Renamed == nullptr);
		break;
	case EKind::InstanceOnlyRemovedModified:
	case EKind::InstanceOnlyEntityClass:
	case EKind::InstanceOnlyEntityClassRemoved:
	case EKind::EntityValueRemove:
	case EKind::EntityValueRename:
	case EKind::NearerLevelRenamedOnLoad:
	case EKind::InstanceValueRename:
		// Not pinned here: RunModifiedInstanceLevel pins what loading keeps itself, RunEntityClassLevel compares whole subtrees,
		// RunEntityExportLevel, RunNearerLevelRenamedOnLoad and RunInstanceRenamedOnLoad pin the entity exports themselves
		break;
	case EKind::ValueRename:
	case EKind::RecordLessComponentRename:
		InTest.TestTrue(*FString::Printf(TEXT("%s: loading renames the component, of class A"), *InWhat), Original == nullptr && Renamed == &InA);
		break;
	case EKind::ValueRenameNewClass:
		InTest.TestTrue(*FString::Printf(TEXT("%s: loading renames the component, of class B"), *InWhat), Original == nullptr && Renamed == &InB);
		break;
	}
}

/** Unloads a package loaded by the test and forgets its class metadata. */
static void UnloadPackage(const FString& InPackageName)
{
	if (UPackage* Loaded = FindPackage(nullptr, *InPackageName))
	{
		ResetLoaders(Loaded);
		ForEachObjectWithPackage(Loaded, [](UObject* Object)
		{
			Object->ClearFlags(RF_Public | RF_Standalone);
			Object->MarkAsGarbage();
			return true;
		});
		Loaded->ClearFlags(RF_Public | RF_Standalone);
		Loaded->MarkAsGarbage();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	}
	if (UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get())
	{
		ClassMetaData->InvalidatePackage(FName(*InPackageName));
	}
}

/** Whether a file holds InText (ASCII). */
static bool FileHoldsText(const FString& InFilename, const FString& InText)
{
	TArray<uint8> Bytes;
	if (!FFileHelper::LoadFileToArray(Bytes, *InFilename))
	{
		return false;
	}
	const FTCHARToUTF8 Utf8(*InText);
	for (int32 Index = 0; Index + Utf8.Length() <= Bytes.Num(); ++Index)
	{
		if (FMemory::Memcmp(Bytes.GetData() + Index, Utf8.Get(), Utf8.Length()) == 0)
		{
			return true;
		}
	}
	return false;
}

/**
 * The prefab's class default level: a copy of the truck prefab of package InSourcePrefab (made by the asset header patcher in a folder of
 * InCopyFolder named after the kind; for PackageMoved, naming the moved package for mesh class InA), read by metadata then loaded with the
 * redirects registered, every entity of its templates compared.
 */
static void RunPrefabLevel(FAutomationTestBase& InTest, EKind InKind, const FString& InKindName, const UClass& InA, const UClass& InB, FName InComponentName, const FString& InSourcePrefab, const FString& InCopyFolder)
{
	const FString CopyPackage = InCopyFolder / InKindName / FPackageName::GetShortName(InSourcePrefab);
	const FString CopyFile = FPackageName::LongPackageNameToFilename(CopyPackage, FPackageName::GetAssetPackageExtension());
	const FTopLevelAssetPath CopyClass{ FName(*CopyPackage), FName(*(FPackageName::GetShortName(InSourcePrefab) + TEXT("_C"))) };
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UnloadPackage(CopyPackage);
	IFileManager::Get().Delete(*CopyFile, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
	ON_SCOPE_EXIT
	{
		UnloadPackage(CopyPackage);
		IFileManager::Get().Delete(*CopyFile, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
	};

	TMap<FString, FString> Renames;
	Renames.Add(InSourcePrefab, CopyPackage);
	const TArray<FString> ToPatch = { InSourcePrefab };
	if (InKind == EKind::PackageMoved)
	{
		Renames.Add(InA.GetOutermost()->GetName(), GetMovedPackageName(InA));
	}
	FAssetHeaderPatcher Patcher;
	Patcher.SetContext(FAssetHeaderPatcher::FContext(Renames, /*bInGatherDependentPackages*/ false, &ToPatch));
	Patcher.PatchAsync().Wait();
	if (!InTest.TestEqual(TEXT("Prefab level: the copy was patched"), Patcher.GetPatchResult(), FAssetHeaderPatcher::EResult::Success))
	{
		return;
	}
	if (InKind == EKind::PackageMoved)
	{
		const bool bNamesMoved = FileHoldsText(CopyFile, GetMovedPackageName(InA));
		InTest.AddInfo(FString::Printf(TEXT("Prefab level: the copy names the moved package %s: %d"), *GetMovedPackageName(InA), int32(bNamesMoved)));
		if (!InTest.TestTrue(TEXT("Prefab level: the copy names the moved package"), bNamesMoved))
		{
			return;
		}
	}

	const FScopedRedirects Redirects(MakeRedirects(InKind, InA, InB, InComponentName));
	ClassMetaData->InvalidatePackage(FName(*CopyPackage));
	const FEntityClassMetaData* Copy = ClassMetaData->FindOrLoad(CopyClass);
	if (!InTest.TestNotNull(TEXT("Prefab level: the copy's metadata"), Copy))
	{
		return;
	}
	TArray<TPair<FSoftObjectPath, FObserved>> FromMetaData;
	// Each record of the copy's template store: its composed record through its node of the store's resolved entity tree, or, for a record
	// loading does not create (no node), the composed record the store holds for it
	const TUniquePtr<Read::FResolvedEntityTree> CopyTree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Copy->Templates, ClassMetaData);
	Copy->Templates.ForEachEntityDepthFirst([&](FEntityMetaDataId Id, int32 Depth)
	{
		const Read::FResolvedEntityId Node = CopyTree->FindByStoreEntity(Id);
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const FEntityMetaDataComposedRecord* Composed = Node.IsSet() ? Read::FindComposedRecord(*CopyTree, Node) : Copy->Templates.FindComposedRecord(Id);
		FromMetaData.Emplace(Copy->Templates.GetEntityPath(Id), ObserveRecord(Composed, Copy->Templates.FindMetadata<FEntityMetaDataSavedRecord>(Id), Copy->Templates.GetEntityIssues(Id)));
	});
	InTest.TestTrue(TEXT("Prefab level: entities read"), !FromMetaData.IsEmpty());

	UEntityPrefab* Loaded = LoadObject<UEntityPrefab>(nullptr, *(CopyPackage + TEXT(".") + FPackageName::GetShortName(CopyPackage)));
	if (!InTest.TestNotNull(TEXT("Prefab level: the copy loads"), Loaded) || !InTest.TestTrue(TEXT("Prefab level: the copy loads with a generated class"), Loaded->GeneratedClass != nullptr))
	{
		return;
	}
	for (const TPair<FSoftObjectPath, FObserved>& Pair : FromMetaData)
	{
		const verse::entity* Entity = Cast<verse::entity>(Pair.Key.ResolveObject());
		const FString What = FString::Printf(TEXT("%s, prefab level, %s"), *InKindName, *Pair.Key.GetSubPathString());
		if (InTest.TestNotNull(*FString::Printf(TEXT("%s: loaded"), *What), Entity))
		{
			// The root holds the mesh component of class InA
			const bool bRoot = Pair.Key.GetSubPathString().IsEmpty();
			CompareWithLoading(InTest, What, Pair.Value, ObserveLive(*Entity), bRoot && IsGuardedKind(InKind));
			if (bRoot)
			{
				PinLoading(InTest, InKind, What, *Entity, InComponentName, InA, InB);
			}
		}
	}
}

/** The instance level: an entity placed in a saved map with a mesh component of class InA (a sort priority set), read then loaded. */
static void RunInstanceLevel(FAutomationTestBase& InTest, EKind InKind, const FString& InKindName, UClass& InA, const UClass& InB)
{
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(InTest, TEXT("ClassRedirectKinds"));
	const FString MapPath = TestContent.GetPackagePath() / FString::Printf(TEXT("CRK_%s"), *InKindName);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Instance level: empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(TEXT("CRK_Entity")));
	verse::mesh_component* Mesh = Entity != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, TSubclassOf<verse::component>(&InA))) : nullptr;
	if (!InTest.TestNotNull(TEXT("Instance level: entity with a mesh placed"), Mesh))
	{
		return;
	}
	SetInt64("TranslucencySortPriority", MapSortPriority, *Mesh);
	const FName ComponentName = Mesh->GetFName();
	const FSoftObjectPath EntityPath(Entity);
	if (!InTest.TestTrue(TEXT("Instance level: map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	const FString MapFile = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	FEntityMetaDataStore Earlier;
	ScanAndCompose(InTest, MapFile, MapPath, ClassMetaData, Earlier);
	const TMap<FString, FObserved> BeforeRedirects = ObserveSubtree(Earlier, ClassMetaData, EntityPath.ToString());
	const FScopedRedirects Redirects(MakeRedirects(InKind, InA, InB, ComponentName));
	FEntityMetaDataStore Store;
	ScanAndCompose(InTest, MapFile, MapPath, ClassMetaData, Store);
	const TMap<FString, FObserved> Fresh = ObserveSubtree(Store, ClassMetaData, EntityPath.ToString());
	const FObserved* Found = Fresh.Find(EntityPath.ToString());
	if (!InTest.TestNotNull(TEXT("Instance level: the entity is in the metadata"), Found))
	{
		return;
	}
	const FObserved FromMetaData = *Found;
	// @todo_sg_metadata compare every kind with a fresh store once compose follows instance-only redirects and redirects with value changes
	// registered after it
	// Composing follows these kinds at the next scan only, so the earlier store, composed again, still reads them as before the redirect
	if (InKind != EKind::InstanceOnly && InKind != EKind::InstanceOnlyRemoved && InKind != EKind::ValueRename)
	{
		CompareEarlierStore(InTest, FString::Printf(TEXT("%s, instance level"), *InKindName), ClassMetaData, EntityPath.ToString(), Fresh, Earlier);
	}
	else
	{
		PinEarlierStoreUnchanged(InTest, FString::Printf(TEXT("%s, instance level"), *InKindName), ClassMetaData, EntityPath.ToString(), BeforeRedirects, Earlier);
	}

	World = UEditorLoadingAndSavingUtils::LoadMap(MapFile);
	if (!InTest.TestNotNull(TEXT("Instance level: the map loaded"), World))
	{
		return;
	}
	const verse::entity* Loaded = Cast<verse::entity>(EntityPath.ResolveObject());
	const FString What = FString::Printf(TEXT("%s, instance level, %s"), *InKindName, *EntityPath.GetSubPathString());
	if (InTest.TestNotNull(*FString::Printf(TEXT("%s: loaded"), *What), Loaded))
	{
		CompareWithLoading(InTest, What, FromMetaData, ObserveLive(*Loaded), IsGuardedKind(InKind));
		PinLoading(InTest, InKind, What, *Loaded, ComponentName, InA, InB);
	}
}

/** Adds InEntity and every entity below it, by path, to Out. */
static void CollectLive(const verse::entity& InEntity, TMap<FString, FObserved>& Out)
{
	Out.Add(FSoftObjectPath(&InEntity).ToString(), ObserveLive(InEntity));
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		CollectLive(*Child, Out);
	}
}

/**
 * An instance-only class redirect on an entity's class: CRK_Instance, an instance of the truck prefab placed in a map, with the prefab's
 * class redirected (instance-only) to entity, or removed. CRK_Instance saves its owned entities in their own packages and has a child of
 * its own, CRK_Added, with a child CRK_AddedGrand, so both an added child and the inherited template child are in packages of their own.
 *
 * Every entity of CRK_Instance's subtree is compared, as metadata and loading give it:
 * - an entity loading does not create is not listed by metadata, or reads NotPresent or Unavailable and is not usable;
 * - an entity loading creates is listed by metadata, and reads what loading gives or reads Unavailable.
 *
 * Measured:
 * - redirected to entity: loading creates CRK_Instance as a plain entity without the prefab's components or template children, and its
 *   added children from their package (metadata: CRK_Instance reads BaseUnavailable, its template children RecordMissing);
 * - removed: loading creates nothing of the subtree and opens none of its children's packages (metadata lists none of the subtree: the scan
 *   does not visit the packages of an owner it leaves out).
 */
static void RunEntityClassLevel(FAutomationTestBase& InTest, EKind InKind, const FString& InKindName, UClass& InPrefabClass)
{
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(InTest, TEXT("ClassRedirectKinds"));
	const FString MapPath = TestContent.GetPackagePath() / FString::Printf(TEXT("CRK_%s"), *InKindName);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Entity class: empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(&InPrefabClass)).SetEntityName(TEXT("CRK_Instance")));
	if (!InTest.TestNotNull(TEXT("Entity class: prefab instance placed"), Instance))
	{
		return;
	}
	verse::entity* Added = UE::SceneGraphAPI::CreateEntity(Instance, verse::entity::StaticClass(), FName(TEXT("CRK_Added")));
	UE::SceneGraphAPI::CreateEntity(Added, verse::entity::StaticClass(), FName(TEXT("CRK_AddedGrand")));
	const FString AddedPath = FSoftObjectPath(Added).ToString();
	UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Instance, true);
	const FString InstancePath = FSoftObjectPath(Instance).ToString();
	if (!InTest.TestTrue(TEXT("Entity class: map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	// The packages of the instance's owned entities, saved by name rather than every dirty package
	TArray<UPackage*> ChildPackages;
	for (TNonNullPtr<verse::entity> Child : Instance->GetEntities())
	{
		if (Child->GetPackage() != World->GetPackage())
		{
			ChildPackages.AddUnique(Child->GetPackage());
		}
	}
	if (!InTest.TestTrue(TEXT("Entity class: the instance's children are in packages of their own (the added one and the template one)"), ChildPackages.Num() >= 2) || !InTest.TestTrue(TEXT("Entity class: the children's packages saved"), UEditorLoadingAndSavingUtils::SavePackages(ChildPackages, /*bOnlyDirty*/ false)))
	{
		return;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	const FString MapFile = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	// Registered before the content is scanned, as ini redirects are at editor startup: the scan applies an entity class's instance-only
	// redirect (HierarchyLoadingRules::GetEntityClassOnLoad). One registered after a package was scanned is not followed until it is scanned again
	// @todo_sg_metadata keep the saved class in the store and apply the redirect at compose, so that a recompose follows it
	TArray<FCoreRedirect> RedirectList;
	if (InKind == EKind::InstanceOnlyEntityClassRemoved)
	{
		RedirectList.Emplace(ECoreRedirectFlags::Type_Class | ECoreRedirectFlags::Category_InstanceOnly | ECoreRedirectFlags::Category_Removed, InPrefabClass.GetPathName(), FName(NAME_None).ToString());
	}
	else
	{
		RedirectList.Emplace(ECoreRedirectFlags::Type_Class | ECoreRedirectFlags::Category_InstanceOnly, InPrefabClass.GetPathName(), verse::entity::StaticClass()->GetPathName());
	}
	const FScopedRedirects Redirects(RedirectList);
	FEntityMetaDataStore Store;
	ScanAndCompose(InTest, MapFile, MapPath, ClassMetaData, Store);
	// The level root is listed whatever the kind, so that an instance not listed is not a store that read nothing
	InTest.TestTrue(TEXT("Entity class: the map's metadata lists entities"), Store.Num() > 0);
	const TMap<FString, FObserved> FromMetaData = ObserveSubtree(Store, ClassMetaData, InstancePath);
	InTest.TestEqual(TEXT("Entity class: the instance is in the metadata unless its class is removed"), FromMetaData.Contains(InstancePath), InKind != EKind::InstanceOnlyEntityClassRemoved);
	InTest.TestTrue(TEXT("Entity class: the instance's added child is in the metadata unless the instance's class is removed"), FromMetaData.Contains(AddedPath) == (InKind != EKind::InstanceOnlyEntityClassRemoved));
	if (InKind == EKind::InstanceOnlyEntityClassRemoved)
	{
		// Nothing of the subtree, the entities of its children's packages included: the scan does not visit the packages of an owner it leaves out
		InTest.TestEqual(TEXT("Entity class: the metadata lists nothing of a removed instance's subtree"), FromMetaData.Num(), 0);
	}

	World = UEditorLoadingAndSavingUtils::LoadMap(MapFile);
	if (!InTest.TestNotNull(TEXT("Entity class: the map loaded"), World))
	{
		return;
	}
	TMap<FString, FObserved> FromLoading;
	if (const verse::entity* Loaded = Cast<verse::entity>(FSoftObjectPath(InstancePath).ResolveObject()))
	{
		CollectLive(*Loaded, FromLoading);
	}
	InTest.AddInfo(FString::Printf(TEXT("%s: loading creates %d entities of the instance's subtree (instance class %s), metadata lists %d"), *InKindName, FromLoading.Num(), FromLoading.Contains(InstancePath) ? *FromLoading[InstancePath].ClassPath : TEXT("<not created>"), FromMetaData.Num()));
	for (const TPair<FString, FObserved>& Pair : FromMetaData)
	{
		const FString What = FString::Printf(TEXT("%s, %s"), *InKindName, *FSoftObjectPath(Pair.Key).GetSubPathString());
		const bool bReadsGuarded = Pair.Value.Status == Read::EReadStatus::Unavailable;
		if (const FObserved* Live = FromLoading.Find(Pair.Key))
		{
			const bool bSame = Pair.Value.ClassPath == Live->ClassPath && Pair.Value.Components == Live->Components && Pair.Value.SortPriority == Live->SortPriority;
			InTest.AddInfo(FString::Printf(TEXT("%s: loading %s; metadata %s (%s, issues %s)%s"), *What, *Live->ToString(), *Pair.Value.ToString(), LexToString(Pair.Value.Status), *LexToString(Pair.Value.Issues), bReadsGuarded ? TEXT(" -- guarded") : bSame ? TEXT("") : TEXT(" -- DIFFERS")));
			InTest.TestTrue(*FString::Printf(TEXT("%s: metadata matches loading, or reads Unavailable"), *What), bSame || bReadsGuarded);
		}
		else
		{
			InTest.AddInfo(FString::Printf(TEXT("%s: loading does not create it; metadata %s (%s, issues %s)"), *What, *Pair.Value.ToString(), LexToString(Pair.Value.Status), *LexToString(Pair.Value.Issues)));
			InTest.TestTrue(*FString::Printf(TEXT("%s: loading does not create it, metadata reads it NotPresent or Unavailable"), *What), Pair.Value.Status == Read::EReadStatus::NotPresent || bReadsGuarded);
			// An entity without a mesh reads NotPresent from the visualization reader whether it exists or not: it must not be usable either
			const FEntityMetaDataId Id = Store.FindEntity(FSoftObjectPath(Pair.Key));
			InTest.TestFalse(*FString::Printf(TEXT("%s: loading does not create it, metadata does not read it as usable (issues %s)"), *What, *LexToString(Store.GetEntityIssues(Id))), Id.IsSet() && Store.IsEntityUsable(Id));
		}
	}
	for (const TPair<FString, FObserved>& Pair : FromLoading)
	{
		InTest.TestTrue(*FString::Printf(TEXT("%s, %s: created by loading, listed by metadata"), *InKindName, *FSoftObjectPath(Pair.Key).GetSubPathString()), FromMetaData.Contains(Pair.Key));
	}
}

/**
 * An instance-only redirect that removes the class of a component an instance level modified (not added): CRK_ModifiedInstance, an instance
 * of a copy of the truck prefab (the copy adds the mesh component InComponentName, of mesh class InA), placed in a map, sets that mesh's sort
 * priority. Then InA is registered as instance-only removed, and the map is read by metadata and loaded, the copy loaded again with the
 * redirect too (as with a redirect of the editor's ini files).
 *
 * Measured (logged): loading drops the mesh, at the prefab level too (the copy's own mesh has the removed class), so the instance's
 * changes to it go with it. Metadata reads the same: the prefab level leaves its added mesh out, and the instance's overrides of a component
 * no parent level still has are dropped (FEntityRecordLevelComposer::ReadComponentOverrides), so the entity is representable and has no
 * mesh. Pinned: loading drops the mesh, and metadata matches loading.
 */
static void RunModifiedInstanceLevel(FAutomationTestBase& InTest, const FString& InKindName, const UClass& InA, FName InComponentName, const FString& InSourcePrefab, const FString& InCopyFolder)
{
	// A copy of the prefab, so that it can be unloaded and loaded again with the redirect registered
	const FString CopyPackage = InCopyFolder / InKindName / FPackageName::GetShortName(InSourcePrefab);
	const FString CopyFile = FPackageName::LongPackageNameToFilename(CopyPackage, FPackageName::GetAssetPackageExtension());
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UnloadPackage(CopyPackage);
	IFileManager::Get().Delete(*CopyFile, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UnloadPackage(CopyPackage);
		IFileManager::Get().Delete(*CopyFile, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
	};
	{
		TMap<FString, FString> Renames;
		Renames.Add(InSourcePrefab, CopyPackage);
		const TArray<FString> ToPatch = { InSourcePrefab };
		FAssetHeaderPatcher Patcher;
		Patcher.SetContext(FAssetHeaderPatcher::FContext(Renames, /*bInGatherDependentPackages*/ false, &ToPatch));
		Patcher.PatchAsync().Wait();
		if (!InTest.TestEqual(TEXT("Modified instance: the prefab copy was patched"), Patcher.GetPatchResult(), FAssetHeaderPatcher::EResult::Success))
		{
			return;
		}
	}
	UEntityPrefab* Copy = LoadObject<UEntityPrefab>(nullptr, *(CopyPackage + TEXT(".") + FPackageName::GetShortName(CopyPackage)));
	if (Copy == nullptr || Copy->GeneratedClass == nullptr)
	{
		InTest.AddError(TEXT("Modified instance: the prefab copy does not load with a generated class"));
		return;
	}

	// The map: an instance of the copy that modifies the mesh the copy added
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(InTest, TEXT("ClassRedirectKinds"));
	const FString MapPath = TestContent.GetPackagePath() / FString::Printf(TEXT("CRK_%s"), *InKindName);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Modified instance: empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Copy->GeneratedClass.Get())).SetEntityName(TEXT("CRK_ModifiedInstance")));
	verse::mesh_component* Mesh = nullptr;
	if (Instance != nullptr)
	{
		for (TNonNullPtr<verse::component> Component : Instance->GetComponents())
		{
			if (Component->GetFName() == InComponentName)
			{
				Mesh = Cast<verse::mesh_component>(static_cast<verse::component*>(Component));
			}
		}
	}
	if (!InTest.TestNotNull(TEXT("Modified instance: the instance holds the copy's mesh"), Mesh) || !InTest.TestTrue(TEXT("Modified instance: the instance holds the copy's mesh, of class A"), Mesh->GetClass() == &InA))
	{
		return;
	}
	SetInt64("TranslucencySortPriority", MapSortPriority, *Mesh);
	const FString InstancePath = FSoftObjectPath(Instance).ToString();
	if (!InTest.TestTrue(TEXT("Modified instance: map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	Instance = nullptr;
	Mesh = nullptr;
	Copy = nullptr;
	// The copy is loaded again below, with the redirect registered
	UnloadPackage(CopyPackage);

	const FString MapFile = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
	const FScopedRedirects Redirects(MakeRedirects(EKind::InstanceOnlyRemovedModified, InA, InA, InComponentName));
	ClassMetaData->InvalidatePackage(FName(*CopyPackage));
	FEntityMetaDataStore Store;
	ScanAndCompose(InTest, MapFile, MapPath, ClassMetaData, Store);
	const TMap<FString, FObserved> FromMetaData = ObserveSubtree(Store, ClassMetaData, InstancePath);
	const FObserved* MetaData = FromMetaData.Find(InstancePath);
	if (!InTest.TestNotNull(TEXT("Modified instance: the instance is in the metadata"), MetaData))
	{
		return;
	}

	World = UEditorLoadingAndSavingUtils::LoadMap(MapFile);
	if (!InTest.TestNotNull(TEXT("Modified instance: the map loaded"), World))
	{
		return;
	}
	const verse::entity* Loaded = Cast<verse::entity>(FSoftObjectPath(InstancePath).ResolveObject());
	const FString What = FString::Printf(TEXT("%s, modified instance level, %s"), *InKindName, *FSoftObjectPath(InstancePath).GetSubPathString());
	if (!InTest.TestNotNull(*FString::Printf(TEXT("%s: loaded"), *What), Loaded))
	{
		return;
	}
	const FObserved Live = ObserveLive(*Loaded);
	const UClass* LiveClass = FindLiveComponentClass(*Loaded, InComponentName);
	// The measure: what loading keeps of the modified mesh
	InTest.AddInfo(FString::Printf(TEXT("%s: measure: loading %s the mesh '%s'%s; loading gives %s"), *What, LiveClass != nullptr ? TEXT("keeps") : TEXT("drops"), *InComponentName.ToString(), LiveClass != nullptr ? *FString::Printf(TEXT(" (class %s, sort priority %s)"), *LiveClass->GetPathName(), *Live.SortPriority) : TEXT(""), *Live.ToString()));
	const bool bReadsGuarded = MetaData->Status == Read::EReadStatus::Unavailable && EnumHasAnyFlags(MetaData->Issues, EIssue::NotRepresentable);
	const bool bSame = MetaData->ClassPath == Live.ClassPath && MetaData->Components == Live.Components && MetaData->SortPriority == Live.SortPriority;
	InTest.AddInfo(FString::Printf(TEXT("%s: metadata %s (%s, issues %s)%s"), *What, *MetaData->ToString(), LexToString(MetaData->Status), *LexToString(MetaData->Issues), bReadsGuarded ? TEXT(" -- guarded (NotRepresentable)") : bSame ? TEXT("") : TEXT(" -- DIFFERS")));
	InTest.TestNull(*FString::Printf(TEXT("%s: loading drops the mesh (pinned)"), *What), LiveClass);
	InTest.TestTrue(*FString::Printf(TEXT("%s: metadata matches loading"), *What), bSame && !EnumHasAnyFlags(MetaData->Issues, EIssue::NotRepresentable));
}

/**
 * A class redirect with a value change on an entity export: CRK_CabTruck, a prefab whose template holds the child CRK_Cab (class entity)
 * with its own child CRK_Seat (a mesh, sort priority 2), and CRK_CabInstance, an instance of CRK_CabTruck placed in a map, which sets
 * CRK_Seat's sort priority to 6 (so the map's package saves CRK_Cab and CRK_Seat too). Then the value change on the entity class is
 * registered (CRK_Cab -> "" for EntityValueRemove, CRK_Cab -> CRK_Cab2 for EntityValueRename), the prefab is loaded again with it, and the
 * map is read by metadata and loaded.
 *
 * Loading renames every export of that class and name (LinkerLoad.cpp FixupExportMap), the prefab's template child and the instance's copy
 * alike:
 * - EntityValueRemove: loading creates neither CRK_Cab nor CRK_Seat; metadata lists neither, or reads them NotPresent and not usable;
 * - EntityValueRename: loading creates CRK_Cab2 with CRK_Seat below it; metadata names the entities by their saved paths, which no entity
 *   loading creates has, so it reads CRK_Cab and CRK_Seat Unavailable with NotRepresentable.
 * Pinned: what loading creates under CRK_CabInstance (the canary).
 */
static void RunEntityExportLevel(FAutomationTestBase& InTest, EKind InKind, const FString& InKindName)
{
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(InTest, TEXT("ClassRedirectKindsCab"));
	const FString PrefabPackage = TestContent.GetPackagePath() / FString::Printf(TEXT("CRK_CabTruck_%s"), *InKindName);
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FPackageName::GetShortName(PrefabPackage), PrefabPackage);
	verse::entity* Template = Prefab != nullptr && Prefab->GeneratedClass != nullptr ? Prefab->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	if (!InTest.TestNotNull(TEXT("Entity export: the prefab and its template"), Template))
	{
		return;
	}
	verse::entity* TemplateCab = UE::SceneGraphAPI::CreateEntity(Template, verse::entity::StaticClass(), FName(TEXT("CRK_Cab")));
	if (!InTest.TestNotNull(TEXT("Entity export: the prefab's template child CRK_Cab"), TemplateCab))
	{
		return;
	}
	verse::entity* TemplateSeat = UE::SceneGraphAPI::CreateEntity(TemplateCab, verse::entity::StaticClass(), FName(TEXT("CRK_Seat")));
	if (!InTest.TestNotNull(TEXT("Entity export: CRK_Cab's child CRK_Seat"), TemplateSeat))
	{
		return;
	}
	verse::mesh_component* TemplateMesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(TemplateSeat, verse::mesh_component::StaticClass()));
	if (!InTest.TestNotNull(TEXT("Entity export: the prefab's template child CRK_Cab with CRK_Seat and its mesh"), TemplateMesh))
	{
		return;
	}
	SetInt64("TranslucencySortPriority", 2, *TemplateMesh);
	const FName CabName = TemplateCab->GetFName();
	const FName SeatName = TemplateSeat->GetFName();
	if (!InTest.TestTrue(TEXT("Entity export: the prefab saved"), UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab)))
	{
		return;
	}

	const FString MapPath = TestContent.GetPackagePath() / FString::Printf(TEXT("CRK_%s"), *InKindName);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Entity export: empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(TEXT("CRK_CabInstance")));
	verse::entity* Cab = nullptr;
	verse::entity* Seat = nullptr;
	if (Instance != nullptr)
	{
		for (TNonNullPtr<verse::entity> Child : Instance->GetEntities())
		{
			if (Child->GetFName() == CabName)
			{
				Cab = Child.Get();
			}
		}
	}
	if (Cab != nullptr)
	{
		for (TNonNullPtr<verse::entity> Child : Cab->GetEntities())
		{
			if (Child->GetFName() == SeatName)
			{
				Seat = Child.Get();
			}
		}
	}
	verse::mesh_component* SeatMesh = Seat != nullptr ? FindComponent<verse::mesh_component>(*Seat) : nullptr;
	InTest.AddInfo(FString::Printf(TEXT("%s: the template child '%s' with its child '%s'; the instance's copies %s, %s"), *InKindName, *CabName.ToString(), *SeatName.ToString(), Cab != nullptr ? TEXT("found") : TEXT("missing"), Seat != nullptr ? TEXT("found") : TEXT("missing")));
	if (!InTest.TestNotNull(TEXT("Entity export: the instance's CRK_Seat has the template's mesh"), SeatMesh))
	{
		return;
	}
	SetInt64("TranslucencySortPriority", MapSortPriority, *SeatMesh);
	const FString InstancePath = FSoftObjectPath(Instance).ToString();
	const FString CabPath = FSoftObjectPath(Cab).ToString();
	const FString SeatPath = FSoftObjectPath(Seat).ToString();
	if (!InTest.TestTrue(TEXT("Entity export: map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	Instance = nullptr;
	Cab = nullptr;
	Seat = nullptr;
	SeatMesh = nullptr;
	Prefab = nullptr;
	Template = nullptr;
	TemplateCab = nullptr;
	TemplateSeat = nullptr;
	TemplateMesh = nullptr;
	// The prefab is loaded again below, with the redirect registered
	UnloadPackage(PrefabPackage);

	const FString EntityClassPath = verse::entity::StaticClass()->GetPathName();
	TArray<FCoreRedirect> RedirectList;
	RedirectList.Emplace_GetRef(ECoreRedirectFlags::Type_Class, EntityClassPath, EntityClassPath).ValueChanges.Add(CabName.ToString(), InKind == EKind::EntityValueRemove ? FString() : FString(TEXT("CRK_Cab2")));
	const FScopedRedirects Redirects(RedirectList);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	ClassMetaData->InvalidatePackage(FName(*PrefabPackage));
	const FString MapFile = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
	FEntityMetaDataStore Store;
	ScanAndCompose(InTest, MapFile, MapPath, ClassMetaData, Store);
	const TMap<FString, FObserved> FromMetaData = ObserveSubtree(Store, ClassMetaData, InstancePath);
	InTest.TestTrue(TEXT("Entity export: the instance is in the metadata"), FromMetaData.Contains(InstancePath));

	World = UEditorLoadingAndSavingUtils::LoadMap(MapFile);
	if (!InTest.TestNotNull(TEXT("Entity export: the map loaded"), World))
	{
		return;
	}
	// The instance itself is created: the canaries below that pin what loading does not create would pass on an instance that is missing
	TMap<FString, FObserved> FromLoading;
	const verse::entity* Loaded = Cast<verse::entity>(FSoftObjectPath(InstancePath).ResolveObject());
	if (InTest.TestNotNull(*FString::Printf(TEXT("%s: loading creates the instance"), *InKindName), Loaded))
	{
		CollectLive(*Loaded, FromLoading);
	}
	TArray<FString> LoadedPaths;
	FromLoading.GetKeys(LoadedPaths);
	LoadedPaths.Sort();
	InTest.AddInfo(FString::Printf(TEXT("%s: loading creates [%s]; metadata lists %d entities of the instance's subtree"), *InKindName, *FString::Join(LoadedPaths, TEXT(", ")), FromMetaData.Num()));
	// The canary: what loading creates under the instance
	const FString RenamedCabPath = InstancePath + TEXT(".CRK_Cab2");
	InTest.TestFalse(*FString::Printf(TEXT("%s: loading creates no CRK_Cab (pinned)"), *InKindName), FromLoading.Contains(CabPath));
	if (InKind == EKind::EntityValueRemove)
	{
		InTest.TestFalse(*FString::Printf(TEXT("%s: loading creates no CRK_Cab2 either (pinned)"), *InKindName), FromLoading.Contains(RenamedCabPath));
		InTest.TestFalse(*FString::Printf(TEXT("%s: loading creates no CRK_Seat (pinned)"), *InKindName), FromLoading.Contains(SeatPath));
	}
	else
	{
		InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates CRK_Cab2 (pinned)"), *InKindName), FromLoading.Contains(RenamedCabPath));
		InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates CRK_Seat below CRK_Cab2 (pinned)"), *InKindName), FromLoading.Contains(RenamedCabPath + TEXT(".") + SeatName.ToString()));
	}

	for (const FString& Path : { CabPath, SeatPath })
	{
		const FString What = FString::Printf(TEXT("%s, %s"), *InKindName, *FSoftObjectPath(Path).GetSubPathString());
		const FObserved* MetaData = FromMetaData.Find(Path);
		InTest.AddInfo(FString::Printf(TEXT("%s: metadata %s"), *What, MetaData != nullptr ? *FString::Printf(TEXT("%s (%s, issues %s)"), *MetaData->ToString(), LexToString(MetaData->Status), *LexToString(MetaData->Issues)) : TEXT("<not listed>")));
		if (InKind == EKind::EntityValueRemove)
		{
			const FEntityMetaDataId Id = Store.FindEntity(FSoftObjectPath(Path));
			InTest.TestTrue(*FString::Printf(TEXT("%s: loading does not create it, metadata does not list it or reads it NotPresent"), *What), MetaData == nullptr || MetaData->Status == Read::EReadStatus::NotPresent);
			InTest.TestFalse(*FString::Printf(TEXT("%s: loading does not create it, metadata does not read it as usable"), *What), Id.IsSet() && Store.IsEntityUsable(Id));
		}
		else
		{
			InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates it under another name, metadata reads it Unavailable (NotRepresentable)"), *What), MetaData != nullptr && MetaData->Status == Read::EReadStatus::Unavailable && EnumHasAnyFlags(MetaData->Issues, EIssue::NotRepresentable));
		}
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UnloadPackage(PrefabPackage);
}

/**
 * A class redirect with a value change renaming the mesh component, on an instance whose level changes nothing (its record, written
 * because the map creates the instance, holds no components delta, and its package saves no component class): CRK_RecordLess, an instance
 * of a copy of the truck prefab (the copy's root holds the mesh component InComponentName, of mesh class InA) placed in a map, changing
 * nothing. Then the value change on InA is registered, the copy loaded again with it, and the map read by metadata and loaded: loading
 * renames the instance's component (the canary, PinLoading), and metadata reads the instance Unavailable with NotRepresentable, whether
 * the rename reaches it through the prefab level the instance inherits or through the components its own package saves.
 */
static void RunRecordLessInstanceLevel(FAutomationTestBase& InTest, const FString& InKindName, const UClass& InA, FName InComponentName, const FString& InSourcePrefab, const FString& InCopyFolder)
{
	const FString CopyPackage = InCopyFolder / InKindName / FPackageName::GetShortName(InSourcePrefab);
	const FString CopyFile = FPackageName::LongPackageNameToFilename(CopyPackage, FPackageName::GetAssetPackageExtension());
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UnloadPackage(CopyPackage);
	IFileManager::Get().Delete(*CopyFile, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UnloadPackage(CopyPackage);
		IFileManager::Get().Delete(*CopyFile, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true);
	};
	{
		TMap<FString, FString> Renames;
		Renames.Add(InSourcePrefab, CopyPackage);
		const TArray<FString> ToPatch = { InSourcePrefab };
		FAssetHeaderPatcher Patcher;
		Patcher.SetContext(FAssetHeaderPatcher::FContext(Renames, /*bInGatherDependentPackages*/ false, &ToPatch));
		Patcher.PatchAsync().Wait();
		if (!InTest.TestEqual(TEXT("Record-less instance: the prefab copy was patched"), Patcher.GetPatchResult(), FAssetHeaderPatcher::EResult::Success))
		{
			return;
		}
	}
	UEntityPrefab* Copy = LoadObject<UEntityPrefab>(nullptr, *(CopyPackage + TEXT(".") + FPackageName::GetShortName(CopyPackage)));
	if (!InTest.TestNotNull(TEXT("Record-less instance: the prefab copy loads"), Copy) || !InTest.TestTrue(TEXT("Record-less instance: the prefab copy loads with a generated class"), Copy->GeneratedClass != nullptr))
	{
		return;
	}

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(InTest, TEXT("ClassRedirectKinds"));
	const FString MapPath = TestContent.GetPackagePath() / FString::Printf(TEXT("CRK_%s"), *InKindName);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Record-less instance: empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Copy->GeneratedClass.Get())).SetEntityName(TEXT("CRK_RecordLess")));
	if (!InTest.TestNotNull(TEXT("Record-less instance: placed"), Instance))
	{
		return;
	}
	const FString InstancePath = FSoftObjectPath(Instance).ToString();
	if (!InTest.TestTrue(TEXT("Record-less instance: map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	Instance = nullptr;
	Copy = nullptr;
	UnloadPackage(CopyPackage);

	const FString MapFile = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
	const FScopedRedirects Redirects(MakeRedirects(EKind::RecordLessComponentRename, InA, InA, InComponentName));
	ClassMetaData->InvalidatePackage(FName(*CopyPackage));
	FEntityMetaDataStore Store;
	ScanAndCompose(InTest, MapFile, MapPath, ClassMetaData, Store);
	const FEntityMetaDataId InstanceId = Store.FindEntity(FSoftObjectPath(InstancePath));
	InTest.AddInfo(FString::Printf(TEXT("%s: the instance has a record of its own: %d; its package's saved classes: %d"), *InKindName, int32(InstanceId.IsSet() && Store.FindMetadata<FEntityMetaDataSavedRecord>(InstanceId) != nullptr), int32(InstanceId.IsSet() && Store.FindMetadata<FEntityMetaDataExportClasses>(InstanceId) != nullptr)));
	const FEntityMetaDataSavedRecord* InstanceRecord = InstanceId.IsSet() ? Store.FindMetadata<FEntityMetaDataSavedRecord>(InstanceId) : nullptr;
	InTest.TestTrue(TEXT("Record-less instance: its level changes no component (its record holds no components delta)"), InstanceRecord == nullptr || InstanceRecord->ComponentsDelta.IsEmpty());
	InTest.TestFalse(TEXT("Record-less instance: its package saves no component class"), InstanceId.IsSet() && Store.FindMetadata<FEntityMetaDataExportClasses>(InstanceId) != nullptr);
	const TMap<FString, FObserved> FromMetaData = ObserveSubtree(Store, ClassMetaData, InstancePath);
	const FObserved* MetaData = FromMetaData.Find(InstancePath);
	if (!InTest.TestNotNull(TEXT("Record-less instance: the instance is in the metadata"), MetaData))
	{
		return;
	}

	World = UEditorLoadingAndSavingUtils::LoadMap(MapFile);
	if (!InTest.TestNotNull(TEXT("Record-less instance: the map loaded"), World))
	{
		return;
	}
	const verse::entity* Loaded = Cast<verse::entity>(FSoftObjectPath(InstancePath).ResolveObject());
	const FString What = FString::Printf(TEXT("%s, record-less instance level, %s"), *InKindName, *FSoftObjectPath(InstancePath).GetSubPathString());
	if (InTest.TestNotNull(*FString::Printf(TEXT("%s: loaded"), *What), Loaded))
	{
		PinLoading(InTest, EKind::RecordLessComponentRename, What, *Loaded, InComponentName, InA, InA);
		CompareWithLoading(InTest, What, *MetaData, ObserveLive(*Loaded), /*bInGuarded*/ true);
	}
}

/**
 * A class value redirect that renames a nested prefab instance in the prefab that holds it, read under an instance of that prefab: CRK_Inner,
 * a prefab whose root has a mesh (sort priority 2) and a child entity Leaf; CRK_Outer, a prefab whose template holds Inner_1, an instance of
 * CRK_Inner that CRK_Outer's level changes nothing on; and CRK_Truck_1, an instance of CRK_Outer placed in a map that changes nothing below it
 * either. Then a value change on CRK_Inner's class renaming Inner_1 to Inner_1_Renamed is registered, CRK_Outer is loaded again with it, and
 * the map is read by metadata and loaded.
 *
 * Loading renames CRK_Outer's export Inner_1 (LinkerLoad.cpp FixupExportMap), so CRK_Truck_1's child, made from it, is Inner_1_Renamed
 * and its Leaf Inner_1_Renamed.Leaf (the canary). Metadata names the child by the saved name: CRK_Outer's template entity Inner_1 reads
 * NotRepresentable, and so do CRK_Truck_1's Inner_1 and Inner_1.Leaf: their readers answer Unavailable. The map's store holds the entities it
 * exports with the record it saved for each; an entity the map saves no record of reads its record from the nearest prefab level that has one,
 * and takes NotRepresentable from every level from the nearest to that one (Compose::Private::DecideHierarchyIssues), CRK_Outer's included.
 */
static void RunNearerLevelRenamedOnLoad(FAutomationTestBase& InTest, const FString& InKindName)
{
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(InTest, TEXT("ClassRedirectKindsNearer"));
	const FString InnerPackage = TestContent.GetPackagePath() / TEXT("CRK_Inner");
	const FString OuterPackage = TestContent.GetPackagePath() / TEXT("CRK_Outer");
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UnloadPackage(OuterPackage);
		UnloadPackage(InnerPackage);
	};
	UEntityPrefab* Inner = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FPackageName::GetShortName(InnerPackage), InnerPackage);
	verse::entity* InnerTemplate = Inner != nullptr && Inner->GeneratedClass != nullptr ? Inner->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	if (!InTest.TestNotNull(TEXT("Nearer level: CRK_Inner and its template"), InnerTemplate))
	{
		return;
	}
	verse::mesh_component* InnerMesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(InnerTemplate, verse::mesh_component::StaticClass()));
	if (!InTest.TestNotNull(TEXT("Nearer level: CRK_Inner's mesh"), InnerMesh))
	{
		return;
	}
	SetInt64("TranslucencySortPriority", 2, *InnerMesh);
	const FName LeafName = UE::SceneGraphAPI::CreateEntity(InnerTemplate, verse::entity::StaticClass(), FName(TEXT("Leaf")))->GetFName();
	if (!InTest.TestTrue(TEXT("Nearer level: CRK_Inner saved"), UE::EntityMetaData::Tests::Utils::SavePrefab(*Inner)))
	{
		return;
	}
	const FTopLevelAssetPath InnerClassPath(Inner->GeneratedClass.Get());

	UEntityPrefab* Outer = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FPackageName::GetShortName(OuterPackage), OuterPackage);
	verse::entity* OuterTemplate = Outer != nullptr && Outer->GeneratedClass != nullptr ? Outer->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	if (!InTest.TestNotNull(TEXT("Nearer level: CRK_Outer and its template"), OuterTemplate))
	{
		return;
	}
	verse::entity* OuterInner = UE::SceneGraphAPI::CreateEntity(OuterTemplate, Inner->GeneratedClass.Get(), FName(TEXT("Inner_1")));
	if (!InTest.TestNotNull(TEXT("Nearer level: CRK_Outer's template holds Inner_1, an instance of CRK_Inner"), OuterInner))
	{
		return;
	}
	const FName InnerName = OuterInner->GetFName();
	const FString RenamedName = InnerName.ToString() + TEXT("_Renamed");
	if (!InTest.TestTrue(TEXT("Nearer level: CRK_Outer saved"), UE::EntityMetaData::Tests::Utils::SavePrefab(*Outer)))
	{
		return;
	}
	const FTopLevelAssetPath OuterClassPath(Outer->GeneratedClass.Get());

	const FString MapPath = TestContent.GetPackagePath() / FString::Printf(TEXT("CRK_%s"), *InKindName);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Nearer level: empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	const verse::entity* Truck = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Outer->GeneratedClass)).SetEntityName(TEXT("CRK_Truck_1")));
	if (!InTest.TestNotNull(TEXT("Nearer level: CRK_Truck_1 placed"), Truck))
	{
		return;
	}
	const FString TruckPath = FSoftObjectPath(Truck).ToString();
	const FString TruckInnerPath = TruckPath + TEXT(".") + InnerName.ToString();
	if (!InTest.TestTrue(TEXT("Nearer level: map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	Truck = nullptr;
	LevelRoot = nullptr;
	OuterInner = nullptr;
	OuterTemplate = nullptr;
	Outer = nullptr;
	InnerMesh = nullptr;
	InnerTemplate = nullptr;
	Inner = nullptr;
	// CRK_Outer is loaded again below, with the redirect registered
	UnloadPackage(OuterPackage);

	TArray<FCoreRedirect> RedirectList;
	RedirectList.Emplace_GetRef(ECoreRedirectFlags::Type_Class, InnerClassPath.ToString(), InnerClassPath.ToString()).ValueChanges.Add(InnerName.ToString(), RenamedName);
	const FScopedRedirects Redirects(RedirectList);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	ClassMetaData->InvalidatePackage(FName(*OuterPackage));
	ClassMetaData->InvalidatePackage(FName(*InnerPackage));
	const FString MapFile = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
	FEntityMetaDataStore Store;
	ScanAndCompose(InTest, MapFile, MapPath, ClassMetaData, Store);
	const FEntityMetaDataId TruckInnerId = Store.FindEntity(FSoftObjectPath(TruckInnerPath));
	InTest.TestTrue(TEXT("Nearer level: the map's store holds CRK_Truck_1's Inner_1"), TruckInnerId.IsSet());
	const FString TruckLeafPath = TruckInnerPath + TEXT(".") + LeafName.ToString();
	const FEntityMetaDataId TruckLeafId = Store.FindEntity(FSoftObjectPath(TruckLeafPath));
	InTest.AddInfo(FString::Printf(TEXT("Nearer level: the map's record of CRK_Truck_1's Inner_1 %d; Inner_1.Leaf in the map's store %d, with a record %d"), int32(TruckInnerId.IsSet() && Store.FindMetadata<FEntityMetaDataSavedRecord>(TruckInnerId) != nullptr), int32(TruckLeafId.IsSet()), int32(TruckLeafId.IsSet() && Store.FindMetadata<FEntityMetaDataSavedRecord>(TruckLeafId) != nullptr)));

	// CRK_Outer's template entity Inner_1: the level loading renames
	const FEntityClassMetaData* OuterClass = ClassMetaData->FindOrLoad(OuterClassPath);
	if (InTest.TestNotNull(TEXT("Nearer level: CRK_Outer is read"), OuterClass))
	{
		EIssue TemplateInnerIssues = EIssue::None;
		bool bTemplateInnerFound = false;
		OuterClass->Templates.ForEachEntity([OuterClass, &InnerName, &TemplateInnerIssues, &bTemplateInnerFound](FEntityMetaDataId Id)
		{
			if (OuterClass->Templates.GetRecord(Id).Name == InnerName)
			{
				bTemplateInnerFound = true;
				TemplateInnerIssues = OuterClass->Templates.GetEntityIssues(Id);
			}
		});
		InTest.TestTrue(TEXT("Nearer level: CRK_Outer's template store holds Inner_1"), bTemplateInnerFound);
		InTest.TestTrue(*FString::Printf(TEXT("Nearer level: CRK_Outer's template entity Inner_1 is NotRepresentable (issues %s)"), *LexToString(TemplateInnerIssues)), EnumHasAnyFlags(TemplateInnerIssues, EIssue::NotRepresentable));
	}

	// CRK_Truck_1's Inner_1 and Inner_1.Leaf
	const TMap<FString, FObserved> FromMetaData = ObserveSubtree(Store, ClassMetaData, TruckPath);
	const FObserved* TruckInner = FromMetaData.Find(TruckInnerPath);
	InTest.AddInfo(FString::Printf(TEXT("%s: metadata lists %d entities of CRK_Truck_1's subtree; Inner_1: %s"), *InKindName, FromMetaData.Num(), TruckInner != nullptr ? *FString::Printf(TEXT("%s (%s, issues %s)"), *TruckInner->ToString(), LexToString(TruckInner->Status), *LexToString(TruckInner->Issues)) : TEXT("<not listed>")));
	InTest.TestTrue(TEXT("Nearer level: CRK_Truck_1's Inner_1 is listed, reads Unavailable with NotRepresentable"), TruckInner != nullptr && TruckInner->Status == Read::EReadStatus::Unavailable && EnumHasAnyFlags(TruckInner->Issues, EIssue::NotRepresentable));
	const FObserved* TruckLeaf = FromMetaData.Find(TruckLeafPath);
	InTest.AddInfo(FString::Printf(TEXT("%s: Inner_1.Leaf: %s"), *InKindName, TruckLeaf != nullptr ? *FString::Printf(TEXT("%s (%s, issues %s)"), *TruckLeaf->ToString(), LexToString(TruckLeaf->Status), *LexToString(TruckLeaf->Issues)) : TEXT("<not listed>")));
	InTest.TestTrue(TEXT("Nearer level: CRK_Truck_1's Inner_1.Leaf is listed, reads Unavailable with NotRepresentable"), TruckLeaf != nullptr && TruckLeaf->Status == Read::EReadStatus::Unavailable && EnumHasAnyFlags(TruckLeaf->Issues, EIssue::NotRepresentable));
	{
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
		const Read::FResolvedEntityId TruckNode = Tree->FindByStoreEntity(Store.FindEntity(FSoftObjectPath(TruckPath)));
		const Read::FResolvedEntityId InnerNode = TruckNode.IsSet() ? Tree->FindChild(TruckNode, InnerName) : Read::FResolvedEntityId();
		if (InTest.TestTrue(TEXT("Nearer level: CRK_Truck_1's Inner_1 is a node of the resolved tree"), InnerNode.IsSet()))
		{
			TArray<TPair<FName, FTopLevelAssetPath>> Components;
			const Read::FReadResult ClassesRead = Read::GetComponentClasses(*Tree, InnerNode, Components);
			InTest.TestEqual(TEXT("Nearer level: CRK_Truck_1's Inner_1's component classes read Unavailable"), FString(LexToString(ClassesRead.Status)), FString(LexToString(Read::EReadStatus::Unavailable)));
		}
	}

	// The canary: loading creates CRK_Truck_1's child under the renamed name
	World = UEditorLoadingAndSavingUtils::LoadMap(MapFile);
	if (!InTest.TestNotNull(TEXT("Nearer level: the map loaded"), World))
	{
		return;
	}
	TMap<FString, FObserved> FromLoading;
	if (const verse::entity* Loaded = Cast<verse::entity>(FSoftObjectPath(TruckPath).ResolveObject()))
	{
		CollectLive(*Loaded, FromLoading);
	}
	TArray<FString> LoadedPaths;
	FromLoading.GetKeys(LoadedPaths);
	LoadedPaths.Sort();
	InTest.AddInfo(FString::Printf(TEXT("%s: loading creates [%s]"), *InKindName, *FString::Join(LoadedPaths, TEXT(", "))));
	InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates CRK_Truck_1 (pinned)"), *InKindName), FromLoading.Contains(TruckPath));
	InTest.TestFalse(*FString::Printf(TEXT("%s: loading creates no child under the saved name Inner_1 (pinned)"), *InKindName), FromLoading.Contains(TruckInnerPath));
	InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates CRK_Truck_1's child under the renamed name (pinned)"), *InKindName), FromLoading.Contains(TruckPath + TEXT(".") + RenamedName));
	InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates Leaf under the renamed child (pinned)"), *InKindName), FromLoading.Contains(TruckPath + TEXT(".") + RenamedName + TEXT(".") + LeafName.ToString()));
}

/**
 * A class value redirect that renames an instance placed in a map, read with a template-only child of the instance: CRK_Car, a prefab whose
 * template holds a child entity Wheel with a mesh (sort priority 2); CRK_Car_1, an instance of CRK_Car placed in a map, which sets Wheel's
 * sort priority to 6, so the map's package saves Wheel. After the map is saved, CRK_Car gains a second child entity Door with a mesh (sort
 * priority 2) and is saved again: the map never exported a Door, so CRK_Car_1's Door is template-only (no store entity, its values all from
 * CRK_Car's template). Then a value change on CRK_Car's class renaming CRK_Car_1 to CRK_Car_1_Renamed is registered, and the map is read by
 * metadata and loaded.
 *
 * Loading renames the map's export CRK_Car_1 (LinkerLoad.cpp FixupExportMap) and creates Wheel and Door under the new name (the canary);
 * CRK_Car's template entities keep their names. Metadata names the entities by their saved paths, which no entity loading creates has:
 * CRK_Car_1 and Wheel, which the map exports, read Unavailable with NotRepresentable (the store's ancestor walk, IsRenamedOnLoad), and so
 * does Door, whose only level, CRK_Car's template entity Door, is not renamed: it takes NotRepresentable from its parent
 * (Read::GetResolvedEntityIssues for a template-only entity).
 */
static void RunInstanceRenamedOnLoad(FAutomationTestBase& InTest, const FString& InKindName)
{
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(InTest, TEXT("ClassRedirectKindsInstance"));
	const FString CarPackage = TestContent.GetPackagePath() / TEXT("CRK_Car");
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UnloadPackage(CarPackage);
	};
	UEntityPrefab* Car = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FPackageName::GetShortName(CarPackage), CarPackage);
	verse::entity* CarTemplate = Car != nullptr && Car->GeneratedClass != nullptr ? Car->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	if (!InTest.TestNotNull(TEXT("Renamed instance: CRK_Car and its template"), CarTemplate))
	{
		return;
	}
	verse::entity* TemplateWheel = UE::SceneGraphAPI::CreateEntity(CarTemplate, verse::entity::StaticClass(), FName(TEXT("Wheel")));
	verse::mesh_component* TemplateWheelMesh = TemplateWheel != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(TemplateWheel, verse::mesh_component::StaticClass())) : nullptr;
	if (!InTest.TestNotNull(TEXT("Renamed instance: CRK_Car's child Wheel and its mesh"), TemplateWheelMesh) || TemplateWheel == nullptr)
	{
		return;
	}
	SetInt64("TranslucencySortPriority", 2, *TemplateWheelMesh);
	const FName WheelName = TemplateWheel->GetFName();
	if (!InTest.TestTrue(TEXT("Renamed instance: CRK_Car saved"), UE::EntityMetaData::Tests::Utils::SavePrefab(*Car)))
	{
		return;
	}
	const FTopLevelAssetPath CarClassPath(Car->GeneratedClass.Get());

	const FString MapPath = TestContent.GetPackagePath() / FString::Printf(TEXT("CRK_%s"), *InKindName);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Renamed instance: empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Car->GeneratedClass)).SetEntityName(TEXT("CRK_Car_1")));
	verse::entity* Wheel = nullptr;
	if (Instance != nullptr)
	{
		for (TNonNullPtr<verse::entity> Child : Instance->GetEntities())
		{
			if (Child->GetFName() == WheelName)
			{
				Wheel = Child.Get();
			}
		}
	}
	verse::mesh_component* WheelMesh = Wheel != nullptr ? FindComponent<verse::mesh_component>(*Wheel) : nullptr;
	if (!InTest.TestNotNull(TEXT("Renamed instance: CRK_Car_1 placed, its Wheel with the template's mesh"), WheelMesh))
	{
		return;
	}
	SetInt64("TranslucencySortPriority", MapSortPriority, *WheelMesh);
	const FName InstanceName = Instance->GetFName();
	const FString RenamedName = InstanceName.ToString() + TEXT("_Renamed");
	const FString InstancePath = FSoftObjectPath(Instance).ToString();
	const FString WheelPath = InstancePath + TEXT(".") + WheelName.ToString();
	if (!InTest.TestTrue(TEXT("Renamed instance: map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath)))
	{
		return;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	Instance = nullptr;
	Wheel = nullptr;
	WheelMesh = nullptr;
	LevelRoot = nullptr;

	// CRK_Car gains Door after the map was saved: the map exports no Door. The template is looked up again, as the save compiled CRK_Car
	CarTemplate = Car->GeneratedClass != nullptr ? Car->GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
	if (!InTest.TestNotNull(TEXT("Renamed instance: CRK_Car's template after the save"), CarTemplate))
	{
		return;
	}
	verse::entity* TemplateDoor = UE::SceneGraphAPI::CreateEntity(CarTemplate, verse::entity::StaticClass(), FName(TEXT("Door")));
	verse::mesh_component* TemplateDoorMesh = TemplateDoor != nullptr ? Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(TemplateDoor, verse::mesh_component::StaticClass())) : nullptr;
	if (!InTest.TestNotNull(TEXT("Renamed instance: CRK_Car's child Door and its mesh"), TemplateDoorMesh) || TemplateDoor == nullptr)
	{
		return;
	}
	SetInt64("TranslucencySortPriority", 2, *TemplateDoorMesh);
	const FName DoorName = TemplateDoor->GetFName();
	const FString DoorPath = InstancePath + TEXT(".") + DoorName.ToString();
	if (!InTest.TestTrue(TEXT("Renamed instance: CRK_Car saved again with Door"), UE::EntityMetaData::Tests::Utils::SavePrefab(*Car)))
	{
		return;
	}
	TemplateDoorMesh = nullptr;
	TemplateDoor = nullptr;
	TemplateWheelMesh = nullptr;
	TemplateWheel = nullptr;
	CarTemplate = nullptr;
	Car = nullptr;
	// CRK_Car is loaded again below, with the redirect registered
	UnloadPackage(CarPackage);

	TArray<FCoreRedirect> RedirectList;
	RedirectList.Emplace_GetRef(ECoreRedirectFlags::Type_Class, CarClassPath.ToString(), CarClassPath.ToString()).ValueChanges.Add(InstanceName.ToString(), RenamedName);
	const FScopedRedirects Redirects(RedirectList);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	ClassMetaData->InvalidatePackage(FName(*CarPackage));
	const FString MapFile = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
	FEntityMetaDataStore Store;
	ScanAndCompose(InTest, MapFile, MapPath, ClassMetaData, Store);
	InTest.TestTrue(TEXT("Renamed instance: the map's store holds CRK_Car_1's Wheel"), Store.FindEntity(FSoftObjectPath(WheelPath)).IsSet());
	InTest.TestFalse(TEXT("Renamed instance: CRK_Car_1's Door is template-only (not in the map's store)"), Store.FindEntity(FSoftObjectPath(DoorPath)).IsSet());

	const TMap<FString, FObserved> FromMetaData = ObserveSubtree(Store, ClassMetaData, InstancePath);
	for (const FString& Path : { InstancePath, WheelPath, DoorPath })
	{
		const FString What = FString::Printf(TEXT("%s, %s"), *InKindName, *FSoftObjectPath(Path).GetSubPathString());
		const FObserved* MetaData = FromMetaData.Find(Path);
		InTest.AddInfo(FString::Printf(TEXT("%s: metadata %s"), *What, MetaData != nullptr ? *FString::Printf(TEXT("%s (%s, issues %s)"), *MetaData->ToString(), LexToString(MetaData->Status), *LexToString(MetaData->Issues)) : TEXT("<not listed>")));
		InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates it under another name, metadata lists it and reads it Unavailable (NotRepresentable)"), *What), MetaData != nullptr && MetaData->Status == Read::EReadStatus::Unavailable && EnumHasAnyFlags(MetaData->Issues, EIssue::NotRepresentable));
	}

	// The canary: loading creates CRK_Car_1 and its children under the renamed name
	World = UEditorLoadingAndSavingUtils::LoadMap(MapFile);
	if (!InTest.TestNotNull(TEXT("Renamed instance: the map loaded"), World))
	{
		return;
	}
	const FString RenamedPath = InstancePath.LeftChop(InstanceName.ToString().Len()) + RenamedName;
	TMap<FString, FObserved> FromLoading;
	if (const verse::entity* Loaded = Cast<verse::entity>(FSoftObjectPath(RenamedPath).ResolveObject()))
	{
		CollectLive(*Loaded, FromLoading);
	}
	TArray<FString> LoadedPaths;
	FromLoading.GetKeys(LoadedPaths);
	LoadedPaths.Sort();
	InTest.AddInfo(FString::Printf(TEXT("%s: loading creates [%s]"), *InKindName, *FString::Join(LoadedPaths, TEXT(", "))));
	InTest.TestNull(*FString::Printf(TEXT("%s: loading creates no entity under the saved name CRK_Car_1 (pinned)"), *InKindName), FSoftObjectPath(InstancePath).ResolveObject());
	InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates CRK_Car_1 under the renamed name (pinned)"), *InKindName), FromLoading.Contains(RenamedPath));
	InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates Wheel under the renamed name (pinned)"), *InKindName), FromLoading.Contains(RenamedPath + TEXT(".") + WheelName.ToString()));
	InTest.TestTrue(*FString::Printf(TEXT("%s: loading creates Door under the renamed name (pinned)"), *InKindName), FromLoading.Contains(RenamedPath + TEXT(".") + DoorName.ToString()));
}

} // namespace UE::EntityMetaData::Tests::ClassRedirectKinds

/**
 * Each kind of class redirect beyond a plain rename, registered at runtime (FCoreRedirects::AddRedirectList) and dropped at the end, against
 * loading at two levels. Mesh class A is the truck prefab root's mesh component's class, B another mesh class of the same super class. Per
 * entity, metadata gives what loading gives (the components by name and class, and the mesh visualization's sort priority), and loading is
 * pinned (the canaries of the rules involved):
 * - None: the control;
 * - InstanceOnly: loading creates the component as B at both levels, the prefab's class default level included: only the class default
 *   object itself is spared (LinkerLoad.cpp FixupExportMap; RecordLoadingRules::GetExportClassPathOnLoad);
 * - InstanceOnlyRemoved: loading drops the component at both levels;
 * - ValueRename: loading renames the component (a Type_Class value change, FixupExportMap); metadata does not follow the rename and reads
 *   the entity holding it Unavailable with NotRepresentable (RecordLoadingRules::IsExportRenamedOnLoad);
 * - ValueRenameNewClass: the same with A redirected to B: loading renames the component and creates it as B;
 * - PackageMoved: the content names an old package for class A, a package redirect leads to A's package (the class redirect lookup follows
 *   package redirects, RecordLoadingRules::RedirectClassPath); prefab level only, the map's entity not being patched;
 * - InstanceOnlyEntityClass / InstanceOnlyEntityClassRemoved: the truck prefab's class redirected (instance-only) to entity, or removed, on
 *   an instance of the prefab placed in a map (RunEntityClassLevel);
 * - InstanceOnlyRemovedModified: A removed (instance-only), on an instance of a copy of the truck prefab that modifies the mesh the prefab
 *   added (RunModifiedInstanceLevel): loading drops the mesh at both levels, and metadata matches;
 * - EntityValueRemove / EntityValueRename: a value change on the entity class removing or renaming a prefab's template child, on an instance
 *   of the prefab placed in a map (RunEntityExportLevel): metadata leaves the removed child out, and reads the renamed one Unavailable;
 * - RecordLessComponentRename: ValueRename on an instance of a copy of the truck prefab that changes nothing (RunRecordLessInstanceLevel):
 *   metadata reads the instance Unavailable;
 * - NearerLevelRenamedOnLoad: a value change renaming a nested prefab instance in the prefab that holds it, read under an instance of that
 *   prefab (RunNearerLevelRenamedOnLoad): metadata reads the instance's child and the child's own child NotRepresentable, as the template entity.
 * - InstanceValueRename: a value change renaming an instance placed in a map, read with a template-only child of the instance
 *   (RunInstanceRenamedOnLoad): metadata reads the instance, its stored child and its template-only child NotRepresentable.
 * At the instance level, a store scanned and composed before the redirect is registered is composed again after it and must read what a
 * fresh store reads (the redirect changes what composing reads, so the compose is a full one), except for InstanceOnly, InstanceOnlyRemoved
 * and ValueRename, which composing follows at the next scan only: for those, the earlier store composed again must still read what it read
 * before the redirect (pinned). The entity class variants register the redirect before the scan only, as ini redirects are at editor
 * startup: the scan applies them.
 *
 * The kinds run in turn, in the order of KindNames, on one truck prefab: each kind registers its redirects for its own duration
 * (FScopedRedirects), makes its maps and prefab copies under names of its own and unloads them, and none changes the truck prefab, so a kind
 * reads what it would read alone. Every event of a kind carries the kind's name as its context.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataClassRedirectKindsTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ClassRedirectKinds", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataClassRedirectKindsTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ClassRedirectKinds;

	// The truck prefab, and the copies the prefab level makes of it, in a folder of their own
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ClassRedirectKindsPrefab"));
	const UEntityPrefab* Source = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, TestContent.GetPackagePath());
	if (Source == nullptr)
	{
		return true;
	}
	UTEST_NOT_NULL("The truck prefab has a generated class", Source->GeneratedClass.Get());
	const verse::entity* SourceRoot = Cast<verse::entity>(Source->GeneratedClass->GetDefaultObject());
	const verse::mesh_component* SourceMesh = SourceRoot != nullptr ? UE::EntityMetaData::Tests::Utils::FindMeshComponent(*SourceRoot) : nullptr;
	UTEST_NOT_NULL("The truck prefab's root has a mesh component", SourceMesh);
	UClass* A = SourceMesh->GetClass();
	// B: the tests' second mesh (SM_TestTruckAlt), a class of the same super class as the truck mesh class A
	UClass* B = LoadObject<UClass>(nullptr, UE::EntityMetaData::Tests::Content::Assets::TruckAltMeshClassPath);
	UTEST_NOT_NULL("Another mesh class", B);
	const FName ComponentName = SourceMesh->GetFName();
	const FString SourcePackage = Source->GetPackage()->GetName();
	UClass& PrefabClass = *Source->GeneratedClass.Get();
	const FString CopyFolder = TestContent.GetPackagePath() / TEXT("Copies");

	// The kinds whose redirect renames an export on load (ValueRename, ValueRenameNewClass, EntityValueRename, RecordLessComponentRename,
	// NearerLevelRenamedOnLoad, InstanceValueRename) report each entity holding the renamed export, and the entities that take the flag from
	// it, not usable (NotRepresentable), as the kinds check. The number follows the entities and composes of each kind, so any number
	AddExpectedMessagePlain(TEXT("is not usable: NotRepresentable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	// InstanceOnlyEntityClass: the scan creates CRK_Instance as a plain entity, so it and the four entities of its subtree are reported not
	// usable (BaseUnavailable, and RecordMissing for its template children), once by the store the kind scans and once by the world metadata
	// of the map it then loads
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 10);
	// InstanceOnlyEntityClass: the map loaded with the redirect, the packages of CRK_Instance's two owned entities (CRK_Added and the
	// template child) import CRK_Instance as an instance of the prefab's class, which loading now creates as a plain entity
	AddExpectedMessagePlain(TEXT("Resolved import with name 'CRK_Instance"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);
	// EntityValueRemove: the value change removes CRK_Cab on load, so the exports it is the outer of (CRK_Seat, then CRK_Seat's components
	// and the mesh component's subobject), in the prefab's class default object and in the map's instance, find no outer
	AddExpectedMessagePlain(TEXT("Failed to load Outer for resource"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 7);

	for (const FKindName& Kind : KindNames)
	{
		const double Start = FPlatformTime::Seconds();
		PushContext(Kind.Name);
		AddInfo(FString::Printf(TEXT("%s: mesh class A %s (the prefab root's component '%s'), B %s."), Kind.Name, *A->GetPathName(), *ComponentName.ToString(), *B->GetPathName()));
		if (Kind.Kind == EKind::InstanceOnlyEntityClass || Kind.Kind == EKind::InstanceOnlyEntityClassRemoved)
		{
			RunEntityClassLevel(*this, Kind.Kind, Kind.Name, PrefabClass);
		}
		else if (Kind.Kind == EKind::InstanceOnlyRemovedModified)
		{
			RunModifiedInstanceLevel(*this, Kind.Name, *A, ComponentName, SourcePackage, CopyFolder);
		}
		else if (Kind.Kind == EKind::EntityValueRemove || Kind.Kind == EKind::EntityValueRename)
		{
			RunEntityExportLevel(*this, Kind.Kind, Kind.Name);
		}
		else if (Kind.Kind == EKind::NearerLevelRenamedOnLoad)
		{
			RunNearerLevelRenamedOnLoad(*this, Kind.Name);
		}
		else if (Kind.Kind == EKind::InstanceValueRename)
		{
			RunInstanceRenamedOnLoad(*this, Kind.Name);
		}
		else if (Kind.Kind == EKind::RecordLessComponentRename)
		{
			RunRecordLessInstanceLevel(*this, Kind.Name, *A, ComponentName, SourcePackage, CopyFolder);
		}
		else
		{
			RunPrefabLevel(*this, Kind.Kind, Kind.Name, *A, *B, ComponentName, SourcePackage, CopyFolder);
			if (Kind.Kind != EKind::PackageMoved)
			{
				RunInstanceLevel(*this, Kind.Kind, Kind.Name, *A, *B);
			}
		}
		PopContext();
		AddInfo(FString::Printf(TEXT("[%s] done in %.1f s"), Kind.Name, FPlatformTime::Seconds() - Start));
	}
	return true;
}

namespace UE::EntityMetaData::Tests::ClassRenameUnderGeneratedStructs
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using namespace UE::EntityMetaData;

static const TCHAR* const SourceMaterialPath = Content::Assets::SecondMaterialPath;
static const TCHAR* const SourceMeshPath = TEXT("/VerseContent/EntityMetaDataTests/SM_TestTruck.SM_TestTruck");
static const TCHAR* const SecondMaterialClassPath = Content::Assets::SecondMaterialClassPath;
static const TCHAR* const SwapMeshPath = TEXT("/VerseContent/EntityMetaDataTests/SM_TestTruckAlt.SM_TestTruckAlt");
/** Content subfolders of a Verse plugin, so the copies get their own generated classes ("<Folders>-<name>"). */
static const TCHAR* const MaterialFolder = TEXT("/VerseContent/EntityMetaDataClassRename/Material");
static const TCHAR* const MeshFolder = TEXT("/VerseContent/EntityMetaDataClassRename/Mesh");
/**
 * The run's content folder for the map and prefabs (UE::EntityMetaData::Tests::FScopedTestContentFolder), set by the test for its duration.
 */
static FString GMapFolder;

/** Full Verse build after rescanning the changed files (the compiler takes its file list from the asset registry). */
static bool RebuildVerse(const TArray<FString>& InChangedFiles)
{
	if (!InChangedFiles.IsEmpty())
	{
		IAssetRegistry::GetChecked().ScanFilesSynchronous(InChangedFiles, /*bForceRescan*/ true);
	}
	ISolarisLoadCompilerModule::FBuildParams Params;
	Params.BuildMode = ISolarisLoadCompilerModule::EBuildMode::All;
	// Null when builds are held back (build barriers): nothing was rebuilt
	const TSharedPtr<FSolBuildResults> Results = ISolarisLoadCompilerModule::Get().RequestRebuild(Params);
	return Results.IsValid() && Results->bSuccess && !Results->HasBuildFailures();
}

/** The live (not reinstanced away) class of that name; Verse prefixes the content subfolders ("<Folder>-<name>"). */
static UClass* FindLiveClass(const FString& InName)
{
	for (TObjectIterator<UClass> It; It; ++It)
	{
		if ((It->GetName() == InName || It->GetName().EndsWith(TEXT("-") + InName)) && !It->HasAnyClassFlags(CLASS_NewerVersionExists))
		{
			return *It;
		}
	}
	return nullptr;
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

static FString FileOf(const FString& InPackageName)
{
	return FPackageName::LongPackageNameToFilename(InPackageName, FPackageName::GetAssetPackageExtension());
}

static FString FolderOnDisk(const TCHAR* InLongPackageFolder)
{
	return FPaths::GetPath(FileOf(FString(InLongPackageFolder) / TEXT("X")));
}

static FString Describe(const TOptional<double>& InValue)
{
	return InValue.IsSet() ? FString::Printf(TEXT("%.3f"), InValue.GetValue()) : FString(TEXT("<none>"));
}

/** A double field of a material slot's value in a mesh component's payload, or a member of a struct field of it; unset when absent. */
static TOptional<double> GetPayloadSlotNumber(const FEntityMetaDataComposedComponent& InMesh, FName InSlotName, FName InFieldName, FName InMemberName = NAME_None)
{
	const FProperty* SlotField = nullptr;
	const void* SlotValue = InMesh.FindPayloadValue(InSlotName, &SlotField);
	const FStructProperty* SlotStruct = CastField<FStructProperty>(SlotField);
	const FProperty* Field = SlotStruct != nullptr ? FindByVerseName(SlotStruct->Struct, InFieldName) : nullptr;
	if (SlotValue == nullptr || Field == nullptr)
	{
		return {};
	}
	if (InMemberName.IsNone())
	{
		const FDoubleProperty* Double = CastField<FDoubleProperty>(Field);
		return Double != nullptr ? TOptional<double>(Double->GetPropertyValue_InContainer(SlotValue)) : TOptional<double>();
	}
	const FStructProperty* Struct = CastField<FStructProperty>(Field);
	const FDoubleProperty* Member = Struct != nullptr ? CastField<FDoubleProperty>(FindByVerseName(Struct->Struct, InMemberName)) : nullptr;
	return Member != nullptr ? TOptional<double>(Member->GetPropertyValue_InContainer(Struct->ContainerPtrToValuePtr<void>(SlotValue))) : TOptional<double>();
}

/** A bool field of a component's payload as 0 / 1; unset when absent. */
static TOptional<double> GetPayloadBool(const FEntityMetaDataComposedComponent& InComponent, FName InFieldName)
{
	const FProperty* Field = nullptr;
	const void* Value = InComponent.FindPayloadValue(InFieldName, &Field);
	const FBoolProperty* Bool = CastField<FBoolProperty>(Field);
	return (Value != nullptr && Bool != nullptr) ? TOptional<double>(Bool->GetPropertyValue(Value) ? 1.0 : 0.0) : TOptional<double>();
}

/** A double field (or a member of a struct field) of a live slot wrapper; unset when absent. */
static TOptional<double> GetLiveNumber(const UObject* InObject, FName InFieldName, FName InMemberName = NAME_None)
{
	const FProperty* Field = InObject != nullptr ? FindByVerseName(InObject->GetClass(), InFieldName) : nullptr;
	if (Field == nullptr)
	{
		return {};
	}
	if (InMemberName.IsNone())
	{
		const FDoubleProperty* Double = CastField<FDoubleProperty>(Field);
		return Double != nullptr ? TOptional<double>(Double->GetPropertyValue_InContainer(InObject)) : TOptional<double>();
	}
	const FStructProperty* Struct = CastField<FStructProperty>(Field);
	const FDoubleProperty* Member = Struct != nullptr ? CastField<FDoubleProperty>(FindByVerseName(Struct->Struct, InMemberName)) : nullptr;
	return Member != nullptr ? TOptional<double>(Member->GetPropertyValue_InContainer(Struct->ContainerPtrToValuePtr<void>(InObject))) : TOptional<double>();
}

static TOptional<double> GetLiveBool(const UObject* InObject, FName InFieldName)
{
	const FBoolProperty* Bool = InObject != nullptr ? CastField<FBoolProperty>(FindByVerseName(InObject->GetClass(), InFieldName)) : nullptr;
	return Bool != nullptr ? TOptional<double>(Bool->GetPropertyValue_InContainer(InObject) ? 1.0 : 0.0) : TOptional<double>();
}

/** The first Verse color property (verse::color) of a material wrapper class; null when it has none. */
static const FStructProperty* FindColorProperty(const UClass* InClass)
{
	if (InClass == nullptr)
	{
		return nullptr;
	}
	for (TFieldIterator<FStructProperty> It(InClass); It; ++It)
	{
		if (It->Struct != nullptr && It->Struct->GetFName() == StaticStruct<verse::color>()->GetFName())
		{
			return *It;
		}
	}
	return nullptr;
}

/**
 * The resolved record of a loaded entity of a world. The record is read once the world's metadata is refreshed and its tree flushed, with
 * OutUseScope set: the caller keeps OutUseScope across every use of the record.
 */
static const FEntityMetaDataComposedRecord* ResolveLoaded(UWorld& InWorld, const verse::entity& InEntity, FAutomationTestBase& InTest, TOptional<UE::EntityMetaData::FMetaDataUseScope>& OutUseScope)
{
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(&InWorld);
	if (!InTest.TestNotNull(TEXT("The world has entity metadata"), WorldMetaData))
	{
		return {};
	}
	WorldMetaData->Refresh();
	const FEntityMetaDataId Id = WorldMetaData->GetStore().FindEntity(FSoftObjectPath(&InEntity));
	InTest.TestTrue(TEXT("The entity is in the metadata"), Id.IsSet());
	const Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(&InWorld);
	OutUseScope.Emplace();
	const FEntityMetaDataComposedRecord* Record = Tree != nullptr ? Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(Id)) : nullptr;
	TArray<TPair<FName, FTopLevelAssetPath>> Components;
	if (Record != nullptr)
	{
		Read::GetComponentClasses(*Record, Components);
	}
	InTest.AddInfo(FString::Printf(TEXT("Metadata of %s: in the store %d, issues %s, generated record %d, components: %s"), *InEntity.GetName(), Id.IsSet(), Id.IsSet() ? *LexToString(WorldMetaData->GetStore().GetEntityIssues(Id)) : TEXT("-"), Record != nullptr, *FString::JoinBy(Components, TEXT(", "), [](const TPair<FName, FTopLevelAssetPath>& Pair) { return Pair.Key.ToString() + TEXT("=") + Pair.Value.GetAssetName().ToString(); })));
	return Record;
}

/**
 * How many times the nested struct name, the generated struct name prefix and the generated structs package path (none expected: a
 * nested struct's tag holds its short name alone), and the given full names, appear in the saved files of this test's map.
 */
static FString ScanSavedFilesForTypeNames(TConstArrayView<FString> InFullNames)
{
	TArray<FString> Files;
	IFileManager::Get().FindFilesRecursive(Files, *FPaths::ProjectContentDir(), TEXT("*.u*"), /*Files*/ true, /*Directories*/ false);
	FString Report;
	for (const FString& File : Files)
	{
		if (!File.Contains(GMapFolder.RightChop(FString(TEXT("/Game/")).Len())))
		{
			continue;
		}
		TArray<uint8> Bytes;
		FFileHelper::LoadFileToArray(Bytes, *File);
		auto Count = [&Bytes](const FString& Text)
		{
			const FTCHARToUTF8 Utf8(*Text);
			int32 Found = 0;
			for (int32 Index = 0; Index + Utf8.Length() <= Bytes.Num(); ++Index)
			{
				Found += FMemory::Memcmp(Bytes.GetData() + Index, Utf8.Get(), Utf8.Length()) == 0 ? 1 : 0;
			}
			return Found;
		};
		Report += FString::Printf(TEXT("%s: nested %d, EntityMetaData_ %d, /Temp/EntityMetaDataTypes %d"), *FPaths::GetCleanFilename(File), Count(UE::EntityMetaData::Generated::GetNestedStructName().ToString()), Count(TEXT("EntityMetaData_")), Count(TEXT("/Temp/EntityMetaDataTypes")));
		for (const FString& Name : InFullNames)
		{
			Report += FString::Printf(TEXT(", %s %d"), *Name, Count(Name));
		}
		Report += TEXT("; ");
	}
	return Report.IsEmpty() ? FString(TEXT("<no saved files found>")) : Report;
}

/** The generated struct names currently cached for the slot classes of a mesh's metadata (from its resolved payload). */
static FString PayloadSlotTypeNames(const FEntityMetaDataComposedComponent& InMesh)
{
	TArray<FString> Names;
	if (const UScriptStruct* Payload = InMesh.Payload.GetScriptStruct())
	{
		for (TFieldIterator<FStructProperty> It(Payload); It; ++It)
		{
			Names.Add(FString::Printf(TEXT("%s=%s"), *It->GetName(), *GetNameSafe(It->Struct)));
		}
		Names.Add(FString::Printf(TEXT("payload=%s"), *Payload->GetName()));
	}
	return FString::Join(Names, TEXT(", "));
}

} // namespace UE::EntityMetaData::Tests::ClassRenameUnderGeneratedStructs

/**
 * Class renames under generated structs. A slot's value is saved as a nested struct of the fixed nested struct name
 * (GetNestedStructName), whatever its class, and the header names the slot's class: a renamed class changes no saved type name, and the
 * header's class path is followed through class redirects. Each variant saves a map, changes a class, loads the map again, and checks
 * that the metadata read from the records saved before the change gives what loading keeps (the mesh class and the values the variant
 * set); the test also reports which generated struct names appear in the saved files.
 * - Material_*: a copy of M_TestSecond (with a generated class of its own) replaces the Tan slot of EMC_Instance, an instance of a prefab
 *   derived from the truck prefab the test makes (MakeTruckPrefab), with Roughness 3.5; then the copy is renamed (IAssetTools, redirector
 *   left). NoAssetRedirectors / AssetRedirectors: verse.EnableAssetClassRedirectors off / on. ClassRedirect: a runtime Type_Class redirect
 *   old -> new is registered after the rename, emulating class redirect support for materials. NoAssetRedirectors: the renamed class
 *   the instance's values name is missing on load, so the metadata leaves the mesh uncomposed, without values or header (its slot classes
 *   unknown), while loading keeps the inherited Tan. ClassRedirect also gives the copy's color
 *   parameters an alpha of 0.25 and sets the slot's color (a color without alpha whose content keeps the material's alpha): the MID the
 *   metadata builds for the slot (BuildMaterialInstances) must set the color loading's MID sets, alpha included, which takes the wrapper
 *   class found through the class redirect (the alpha rule of an unknown class writes 1).
 * - Mesh_AssetRedirectors: a copy of the truck mesh (with a generated mesh component class of its own) on an entity EMC_MeshHolder,
 *   CastShadow false and its Tan slot replaced by M_TestSecond with Roughness 3.5; then the mesh copy is renamed with
 *   verse.EnableAssetClassRedirectors on.
 * - MeshSwap: the same entity as Mesh_AssetRedirectors; then the mesh copy is replaced by another mesh (SM_TestTruckAlt) under the same
 *   path (the generated class keeps its path, its slots change).
 * ClassRedirect matches loading by design: the values saved for the old class read into the renamed class by property name, as loading
 * reads them.
 * Solaris reads verse.EnableAssetClassRedirectors only when it gathers the Verse package list, which it keeps until the list is invalidated:
 * each variant invalidates the list after setting the variable, so its Verse builds use the variant's value whatever the session built
 * before, and checks that the old class path redirects exactly when the variant says it should (asset class redirectors on, or a class
 * redirect registered).
 * The test deletes its copies and rebuilds Verse at the end.
 */
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FEntityMetaDataClassRenameTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.ClassRenameUnderGeneratedStructs", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
void FEntityMetaDataClassRenameTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	for (const TCHAR* Variant : { TEXT("Material_NoAssetRedirectors"), TEXT("Material_AssetRedirectors"), TEXT("Material_ClassRedirect"), TEXT("Mesh_AssetRedirectors"), TEXT("MeshSwap") })
	{
		OutBeautifiedNames.Add(Variant);
		OutTestCommands.Add(Variant);
	}
}

bool FEntityMetaDataClassRenameTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::ClassRenameUnderGeneratedStructs;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, UE::EntityMetaData::Tests::Utils::TestContentPlugin, TEXT("the rename of a class under generated structs (M_TestSecond and the truck meshes)")))
	{
		return true;
	}
	UObject* SourceMaterial = LoadObject<UObject>(nullptr, SourceMaterialPath);
	UObject* SourceMesh = LoadObject<UObject>(nullptr, SourceMeshPath);
	UObject* SwapMesh = LoadObject<UObject>(nullptr, SwapMeshPath);
	UTEST_NOT_NULL("The material M_TestSecond (VerseContent)", SourceMaterial);
	UTEST_NOT_NULL("The truck mesh SM_TestTruck (VerseContent)", SourceMesh);
	UTEST_NOT_NULL("The swap mesh SM_TestTruckAlt (VerseContent)", SwapMesh);
	const bool bMaterial = Parameters.StartsWith(TEXT("Material_"));
	const bool bMeshSwap = Parameters == TEXT("MeshSwap");
	const bool bAssetRedirectors = Parameters.Contains(TEXT("AssetRedirectors")) && !Parameters.Contains(TEXT("NoAssetRedirectors"));
	const bool bClassRedirect = Parameters.Contains(TEXT("ClassRedirect"));

	// Settings for the variant, restored at the end
	// Restored, value and priority, inside the scope exit below, before its closing build
	TOptional<UE::EntityMetaData::Tests::Utils::FScopedBoolCVar> Redirectors(InPlace, TEXT("verse.EnableAssetClassRedirectors"), bAssetRedirectors);
	if (!TestNotNull(TEXT("verse.EnableAssetClassRedirectors exists"), Redirectors->Variable))
	{
		return false;
	}
	TArray<FCoreRedirect> AddedClassRedirects;
	const TCHAR* CopyFolder = bMaterial ? MaterialFolder : MeshFolder;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		if (!AddedClassRedirects.IsEmpty())
		{
			FCoreRedirects::RemoveRedirectList(AddedClassRedirects, TEXT("EntityMetaDataClassRenameTest"));
		}
		IFileManager::Get().DeleteDirectory(*FolderOnDisk(CopyFolder), /*RequireExists*/ false, /*Tree*/ true);
		IAssetRegistry::GetChecked().ScanPathsSynchronous({ FString(CopyFolder) }, /*bForceRescan*/ true);
		// The variable back before the closing build, and the package list gathered again with it, so this build and the Verse builds after
		// the test use the value the session had before the test
		Redirectors.Reset();
		ISolarisModule::Get().InvalidateCachedAllVersePackages();
		if (!RebuildVerse({}))
		{
			AddError(TEXT("The closing Verse build failed: the copy's Verse classes may still be live"));
		}
	};
	UTEST_EQUAL("verse.EnableAssetClassRedirectors holds the variant's value", Redirectors->Variable->GetBool(), bAssetRedirectors);
	ISolarisModule::Get().InvalidateCachedAllVersePackages();
	IFileManager::Get().DeleteDirectory(*FolderOnDisk(CopyFolder), /*RequireExists*/ false, /*Tree*/ true);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("ClassRenameUnderGeneratedStructs"));
	TGuardValue<FString> MapFolderGuard(GMapFolder, TestContent.GetPackagePath());
	// The base of the Material_* variants' prefab
	const UEntityPrefab* BasePrefab = nullptr;
	if (bMaterial)
	{
		BasePrefab = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, TestContent.GetPackagePath());
		if (BasePrefab == nullptr)
		{
			return true;
		}
	}
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8).Replace(TEXT("-"), TEXT("_"));
	const FString CopyName = FString::Printf(TEXT("EMRCopy_%s"), *RunId);
	const FString RenamedName = FString::Printf(TEXT("EMRRenamed_%s"), *RunId);
	IAssetTools& AssetTools = FModuleManager::LoadModuleChecked<FAssetToolsModule>("AssetTools").Get();

	// A copy with its own generated class
	UObject* Copy = AssetTools.DuplicateAsset(CopyName, CopyFolder, bMaterial ? SourceMaterial : SourceMesh);
	UTEST_NOT_NULL("The copy was made", Copy);
	if (bClassRedirect)
	{
		// The copy's color parameters with an alpha of 0.25, so that keeping the material's alpha differs from writing 1
		UMaterial* CopyMaterial = Cast<UMaterial>(Copy);
		UTEST_NOT_NULL("The material copy is a material", CopyMaterial);
		int32 NumColorParameters = 0;
		CopyMaterial->PreEditChange(nullptr);
		for (UMaterialExpression* Expression : CopyMaterial->GetPartial<FMaterialBuildData>().GetExpressions())
		{
			if (UMaterialExpressionVectorParameter* ColorParameter = Cast<UMaterialExpressionVectorParameter>(Expression))
			{
				ColorParameter->DefaultValue.A = 0.25f;
				++NumColorParameters;
			}
		}
		CopyMaterial->PostEditChange();
		UTEST_TRUE("The material copy has a color parameter", NumColorParameters > 0);
	}
	UTEST_TRUE("The copy saved", UEditorLoadingAndSavingUtils::SavePackages({ Copy->GetPackage() }, /*bOnlyDirty*/ false));
	const FString CopyFile = FileOf(Copy->GetPackage()->GetName());
	UTEST_TRUE("Verse builds with the copy", RebuildVerse({ CopyFile }));
	UClass* CopyClass = FindLiveClass(CopyName);
	UTEST_NOT_NULL("The copy has a generated class", CopyClass);
	const FString CopyClassPath = CopyClass->GetPathName();
	AddInfo(FString::Printf(TEXT("Copy %s, generated class %s"), *Copy->GetPathName(), *CopyClassPath));

	// The map: Material_*: an instance of a prefab derived from the truck prefab whose Tan slot is the copy, Roughness 3.5; Mesh*: an entity with
	// the mesh copy, CastShadow false, its Tan slot replaced by M_TestSecond with Roughness 3.5
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(false);
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	FName EntityName;
	if (bMaterial)
	{
		// A prefab derived from the truck prefab, saved with its metadata, and its instance (the metadata resolves the instance over the prefab)
		UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(BasePrefab->GeneratedClass), *FString::Printf(TEXT("EMC_Prefab_%s"), *RunId), GMapFolder / FString::Printf(TEXT("EMC_Prefab_%s"), *RunId));
		UTEST_NOT_NULL("The prefab was made", Prefab);
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
		UTEST_TRUE("The prefab saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Prefab));
		World = UEditorLoadingAndSavingUtils::NewBlankMap(false);
		LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
		EntityName = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName("EMC_Instance"))->GetFName();
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*FindInLevel(World, EntityName));
		UTEST_NOT_NULL("The instance has a mesh", Mesh);
		const FObjectProperty* TanSlot = CastFieldChecked<FObjectProperty>(FindByVerseName(Mesh->GetClass(), "Tan"));
		verse::asset* Wrapper = NewObject<verse::asset>(Mesh, CopyClass, NAME_None, Mesh->GetMaskedFlags(RF_PropagateToSubObjects));
		Wrapper->SetFromAsset(FAssetData(Copy));
		if (FOverridableManager::Get().IsEnabled(Wrapper))
		{
			FOverridableManager::Get().OverrideAllObjectProperties(Wrapper);
		}
		EditLikeDetailsPanel({ TanSlot }, [&]() { TanSlot->SetObjectPropertyValue_InContainer(Mesh, Wrapper); }, *Mesh);
		SetDouble("Roughness", 3.5, *Wrapper);
		if (bClassRedirect)
		{
			// A color whose content keeps the material's alpha (uploaded at 44.00 or later), set away from the material's
			const FStructProperty* Color = FindColorProperty(CopyClass);
			UTEST_NOT_NULL("The copy's class has a color parameter", Color);
			UTEST_TRUE("The color is declared by content that keeps the material's alpha", verse::MaterialReflection::ShouldPreserveColorAlpha(Color));
			EditLikeDetailsPanel({ Color }, [&]()
			{
				verse::color& Value = *Color->ContainerPtrToValuePtr<verse::color>(Wrapper);
				Value.R = 0.3;
				Value.G = 0.4;
				Value.B = 0.5;
			}, *Wrapper);
		}
	}
	else
	{
		verse::entity* Holder = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot).SetEntityName("EMC_MeshHolder"));
		EntityName = Holder->GetFName();
		verse::component* Mesh = UE::SceneGraphAPI::CreateComponent(Holder, TSubclassOf<verse::component>(CopyClass));
		UTEST_NOT_NULL("The entity has the mesh copy", Mesh);
		const FBoolProperty* CastShadow = CastFieldChecked<FBoolProperty>(FindByVerseName(Mesh->GetClass(), "CastShadow"));
		EditLikeDetailsPanel({ CastShadow }, [&]() { CastShadow->SetPropertyValue_InContainer(Mesh, false); }, *Mesh);
		UClass* SecondMaterialClass = LoadObject<UClass>(nullptr, SecondMaterialClassPath);
		UTEST_NOT_NULL("M_TestSecond's generated class", SecondMaterialClass);
		const FObjectProperty* TanSlot = CastField<FObjectProperty>(FindByVerseName(Mesh->GetClass(), "Tan"));
		UTEST_NOT_NULL("The mesh copy has a Tan slot", TanSlot);
		verse::asset* Wrapper = NewObject<verse::asset>(Mesh, SecondMaterialClass, NAME_None, Mesh->GetMaskedFlags(RF_PropagateToSubObjects));
		Wrapper->SetFromAsset(FAssetData(SourceMaterial));
		if (FOverridableManager::Get().IsEnabled(Wrapper))
		{
			FOverridableManager::Get().OverrideAllObjectProperties(Wrapper);
		}
		EditLikeDetailsPanel({ TanSlot }, [&]() { TanSlot->SetObjectPropertyValue_InContainer(Mesh, Wrapper); }, *Mesh);
		SetDouble("Roughness", 3.5, *Wrapper);
	}
	const FString MapPath = GMapFolder / FString::Printf(TEXT("EMC_Map_%s"), *RunId);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));

	// Before the change: the map from disk, its metadata, and the generated struct names in the saved files
	UEditorLoadingAndSavingUtils::NewBlankMap(false);
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	UTEST_NOT_NULL("Before: the map loaded", World);
	TArray<FString> TypeNamesBefore;
	{
		const verse::entity* Loaded = FindInLevel(World, EntityName);
		UTEST_NOT_NULL("Before: the entity loaded", Loaded);
		TOptional<UE::EntityMetaData::FMetaDataUseScope> UseScope;
		const FEntityMetaDataComposedRecord* Record = ResolveLoaded(*World, *Loaded, *this, UseScope);
		const FEntityMetaDataComposedComponent* Mesh = Record != nullptr ? Record->FindComponentOfKeyType<verse::mesh_component>() : nullptr;
		UTEST_NOT_NULL("Before: the metadata has the mesh", Mesh);
		AddInfo(FString::Printf(TEXT("Before: metadata payload structs: %s"), *PayloadSlotTypeNames(*Mesh)));
		for (TFieldIterator<FStructProperty> It(Mesh->Payload.GetScriptStruct()); It; ++It)
		{
			TypeNamesBefore.AddUnique(GetNameSafe(It->Struct));
		}
		TypeNamesBefore.AddUnique(GetNameSafe(Mesh->Payload.GetScriptStruct()));
		TypeNamesBefore.AddUnique(GetNameSafe(Mesh->Header.IsSet() ? FEntityMetaDataSavedComponentHeader::StaticStruct() : nullptr));
		if (bMaterial)
		{
			TestEqual(TEXT("Before: the metadata has the slot's Roughness"), Describe(GetPayloadSlotNumber(*Mesh, "Tan", "Roughness")), FString(TEXT("3.500")));
		}
		else
		{
			TestEqual(TEXT("Before: the metadata has CastShadow false"), Describe(GetPayloadBool(*Mesh, "CastShadow")), FString(TEXT("0.000")));
			TestEqual(TEXT("Before: the metadata has the Tan slot's Roughness"), Describe(GetPayloadSlotNumber(*Mesh, "Tan", "Roughness")), FString(TEXT("3.500")));
		}
	}
	AddInfo(FString::Printf(TEXT("Saved files: generated struct names found: %s"), *ScanSavedFilesForTypeNames(TypeNamesBefore)));

	// The change, with the map unloaded; only the changed content is saved; Verse rebuilt
	UEditorLoadingAndSavingUtils::NewBlankMap(false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TArray<FString> ChangedFiles = { CopyFile };
	if (bMeshSwap)
	{
		TArray<UObject*> ToDelete = { Copy };
		UTEST_TRUE("The mesh copy was deleted", ObjectTools::ForceDeleteObjects(ToDelete, /*bShowConfirmation*/ false) == 1);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UObject* Swapped = AssetTools.DuplicateAsset(CopyName, CopyFolder, SwapMesh);
		UTEST_NOT_NULL("Another mesh was put under the copy's path", Swapped);
		UTEST_TRUE("The swapped mesh saved", UEditorLoadingAndSavingUtils::SavePackages({ Swapped->GetPackage() }, /*bOnlyDirty*/ false));
	}
	else
	{
		TArray<FAssetRenameData> Renames;
		Renames.Emplace(Copy, FString(CopyFolder), RenamedName);
		UTEST_TRUE("The copy was renamed", AssetTools.RenameAssets(Renames));
		UTEST_TRUE("Content packages saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ FString(CopyFolder), GMapFolder }, /*bSaveMapPackages*/ false));
		ChangedFiles.Add(FileOf(FString(CopyFolder) / RenamedName));
	}
	UTEST_TRUE("Verse builds after the change", RebuildVerse(ChangedFiles));
	UClass* NewClass = bMeshSwap ? FindLiveClass(CopyName) : FindLiveClass(RenamedName);
	UTEST_NOT_NULL("After: the changed asset has a generated class", NewClass);
	if (bClassRedirect && NewClass->GetPathName() != CopyClassPath)
	{
		AddedClassRedirects.Emplace(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(CopyClassPath), FCoreRedirectObjectName(NewClass->GetPathName()));
		FCoreRedirects::AddRedirectList(AddedClassRedirects, TEXT("EntityMetaDataClassRenameTest"));
	}
	const FCoreRedirectObjectName RedirectedClass = FCoreRedirects::GetRedirectedName(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(CopyClassPath));
	AddInfo(FString::Printf(TEXT("After (asset class redirectors %d, emulated class redirect %d): class %s; old class path %s redirects to %s"), bAssetRedirectors, bClassRedirect, *NewClass->GetPathName(), *CopyClassPath, *RedirectedClass.ToString()));
	if (!bMeshSwap)
	{
		TestEqual(TEXT("After: the old class path redirects exactly when the variant's setting says so"), RedirectedClass.ToString() != CopyClassPath, bAssetRedirectors || bClassRedirect);
	}

	// The renamed material class not redirected: each compose of EMC_Instance from the records saved before the rename finds the class its
	// mesh's values name missing, leaves the mesh uncomposed, and reports the instance not usable (StaleRecord), as checked below. The map
	// load and the read below each compose it, so any number
	if (bMaterial && !bAssetRedirectors && !bClassRedirect)
	{
		AddExpectedMessagePlain(TEXT("could not be resolved: a class its values name is missing"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
		AddExpectedMessagePlain(TEXT("is not usable: StaleRecord"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	}

	// The map loaded again
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	UTEST_NOT_NULL("After: the map loaded", World);
	const verse::entity* Loaded = FindInLevel(World, EntityName);
	UTEST_NOT_NULL("After: the entity loaded", Loaded);
	const verse::mesh_component* LoadedMesh = FindComponent<verse::mesh_component>(*Loaded);
	const UObject* LoadedTan = nullptr;
	if (LoadedMesh != nullptr && FindByVerseName(LoadedMesh->GetClass(), "Tan") != nullptr)
	{
		LoadedTan = SlotWrapper(*LoadedMesh, "Tan");
	}

	// The metadata, read from the records saved before the change
	TOptional<UE::EntityMetaData::FMetaDataUseScope> UseScope;
	const FEntityMetaDataComposedRecord* Record = ResolveLoaded(*World, *Loaded, *this, UseScope);
	const FEntityMetaDataComposedComponent* Mesh = Record != nullptr ? Record->FindComponentOfKeyType<verse::mesh_component>() : nullptr;
	TArray<const UClass*> HeaderClasses;
	if (const FEntityMetaDataComponentHeader* Header = Mesh != nullptr ? Mesh->Header.GetPtrOrNull() : nullptr)
	{
		for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : Header->SubObjects)
		{
			HeaderClasses.Add(Header->FindSubObjectClass(Pair.Key));
		}
		AddInfo(FString::Printf(TEXT("After: metadata payload structs: %s; slot classes [%s]"), *PayloadSlotTypeNames(*Mesh), *FString::JoinBy(HeaderClasses, TEXT(", "), [](const UClass* Class) { return GetNameSafe(Class); })));
	}
	const FString LoadedClass = LoadedMesh != nullptr ? LoadedMesh->GetClass()->GetName() : FString(TEXT("<no mesh>"));
	const FString MetaDataClass = Mesh != nullptr ? GetNameSafe(Mesh->Class) : FString(TEXT("<no mesh>"));
	AddInfo(FString::Printf(TEXT("After: loading: mesh %s, Tan %s; metadata: mesh %s"), *LoadedClass, *GetNameSafe(LoadedTan ? LoadedTan->GetClass() : nullptr), *MetaDataClass));
	TestEqual(TEXT("After: the metadata's mesh class matches loading"), MetaDataClass, LoadedClass);
	if (bMaterial)
	{
		const FString LoadedRoughness = Describe(GetLiveNumber(LoadedTan, "Roughness"));
		const FString MetaDataRoughness = Mesh != nullptr ? Describe(GetPayloadSlotNumber(*Mesh, "Tan", "Roughness")) : FString(TEXT("<no mesh>"));
		AddInfo(FString::Printf(TEXT("Result: Tan Roughness: loading %s, metadata %s"), *LoadedRoughness, *MetaDataRoughness));
		TestEqual(TEXT("After: the metadata's Tan Roughness matches loading"), MetaDataRoughness, LoadedRoughness);
		// A mesh the level could not compose (the renamed class its values name is missing, with no redirect) holds no values and no
		// header: its slot classes are unknown (Unavailable), never the parent level's (FEntityRecordLevelComposer::ClearValuesOfUncomposed)
		const bool bMeshUncomposed = Mesh != nullptr && Record != nullptr && Record->UncomposedComponents.ContainsByPredicate([Mesh, Record](const FEntityMetaDataUncomposedComponent& Entry) { const FEntityMetaDataComposedComponent* Named = Record->Components.Find(Entry.Name); return Named == Mesh; });
		TestEqual(TEXT("After: the metadata's mesh is uncomposed exactly when the renamed class is not redirected"), bMeshUncomposed, !bAssetRedirectors && !bClassRedirect);
		if (bMeshUncomposed && Mesh != nullptr)
		{
			AddInfo(TEXT("After: the metadata's mesh is uncomposed: no header, its slot classes unknown"));
			TestFalse(TEXT("After: the uncomposed mesh holds no header"), Mesh->Header.IsSet());
		}
		else
		{
			TestTrue(TEXT("After: the metadata's slot classes include the class loading put in Tan"), LoadedTan != nullptr && HeaderClasses.Contains(LoadedTan->GetClass()));
		}
		if (bClassRedirect)
		{
			// The color the slot's MID sets: loading's (the wrapper of the renamed class) and the metadata's (BuildMaterialInstances)
			verse::material* LoadedWrapper = Cast<verse::material>(const_cast<UObject*>(LoadedTan));
			const UMaterialInstanceDynamic* LiveMID = LoadedWrapper != nullptr ? Cast<UMaterialInstanceDynamic>(LoadedWrapper->GetMaterialInterface()) : nullptr;
			UTEST_NOT_NULL("After: loading's Tan draws a MID", LiveMID);
			UTEST_NOT_NULL("After: the metadata has the mesh", Mesh);
			const UObject* MeshAsset = LoadedMesh != nullptr ? UE::EntityMetaData::Read::GetMeshAssetPathFromRecord(*Record).TryLoad() : nullptr;
			UTEST_NOT_NULL("After: the mesh asset loads", MeshAsset);
			TArray<TObjectPtr<UMaterialInterface>> Built;
			UTEST_TRUE("After: the metadata's Tan slot is an override", UE::EntityMetaData::Tests::Utils::BuildRecordMaterials(*Record, *MeshAsset, nullptr, Built));
			const int32 TanIndex = UE::SceneGraph::MeshMaterialSlots::GetSlotIndex(*MeshAsset, TEXT("Tan"));
			const UMaterialInstanceDynamic* MetaDataMID = Built.IsValidIndex(TanIndex) ? Cast<UMaterialInstanceDynamic>(Built[TanIndex].Get()) : nullptr;
			UTEST_NOT_NULL("After: the metadata's Tan slot draws a MID", MetaDataMID);
			UTEST_TRUE("After: loading's MID sets a color", !LiveMID->VectorParameterValues.IsEmpty());
			for (const FVectorParameterValue& LiveValue : LiveMID->VectorParameterValues)
			{
				const FVectorParameterValue* MetaDataValue = MetaDataMID->VectorParameterValues.FindByPredicate([&LiveValue](const FVectorParameterValue& Value) { return Value.ParameterInfo.Name == LiveValue.ParameterInfo.Name; });
				AddInfo(FString::Printf(TEXT("Result: Tan color %s: loading %s, metadata %s"), *LiveValue.ParameterInfo.Name.ToString(), *LiveValue.ParameterValue.ToString(), MetaDataValue != nullptr ? *MetaDataValue->ParameterValue.ToString() : TEXT("<not set>")));
				TestTrue(*FString::Printf(TEXT("After: loading keeps the material's alpha of %s (the alpha rule applies)"), *LiveValue.ParameterInfo.Name.ToString()), FMath::IsNearlyEqual(LiveValue.ParameterValue.A, 0.25f));
				TestTrue(*FString::Printf(TEXT("After: the metadata's MID sets %s as loading's, alpha included"), *LiveValue.ParameterInfo.Name.ToString()), MetaDataValue != nullptr && MetaDataValue->ParameterValue.Equals(LiveValue.ParameterValue, KINDA_SMALL_NUMBER));
			}
		}
	}
	else
	{
		const FString LoadedCastShadow = Describe(GetLiveBool(LoadedMesh, "CastShadow"));
		const FString MetaDataCastShadow = Mesh != nullptr ? Describe(GetPayloadBool(*Mesh, "CastShadow")) : FString(TEXT("<no mesh>"));
		const FString LoadedRoughness = Describe(GetLiveNumber(LoadedTan, "Roughness"));
		const FString MetaDataRoughness = Mesh != nullptr ? Describe(GetPayloadSlotNumber(*Mesh, "Tan", "Roughness")) : FString(TEXT("<no mesh>"));
		AddInfo(FString::Printf(TEXT("Result: CastShadow: loading %s, metadata %s; Tan Roughness: loading %s, metadata %s; Tan class: loading %s"), *LoadedCastShadow, *MetaDataCastShadow, *LoadedRoughness, *MetaDataRoughness, *GetNameSafe(LoadedTan ? LoadedTan->GetClass() : nullptr)));
		TestEqual(TEXT("After: the metadata's CastShadow matches loading"), MetaDataCastShadow, LoadedCastShadow);
		TestEqual(TEXT("After: the metadata's Tan Roughness matches loading"), MetaDataRoughness, LoadedRoughness);
	}
	return true;
}

namespace UE::EntityMetaData::Tests::SubObjectClassRename
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using namespace UE::EntityMetaData;

static const TCHAR* const HolderName = TEXT("entity_metadata_rename_part_holder_component");
static const TCHAR* const PartName = TEXT("entity_metadata_rename_part");
static const TCHAR* const RenamedPartName = TEXT("entity_metadata_rename_part_renamed");

/** Source of the test types: a component whose editable field holds an instance of a plain Verse class (not a material). */
static FString TestVerseSource(const TCHAR* InPartClassName)
{
	return FString::Printf(TEXT("using { /Verse.org/SceneGraph }\nusing { /Verse.org/Simulation }\n\n# Test types of ManualOnly.EntityMetaData.Parity.SubObjectClassRename (written and deleted by the test)\n%s<public> := class<concrete>:\n    @editable\n    var Strength<public> : float = 1.0\n\n%s<public> := class<final_super>(component):\n    @editable\n    var Part<public> : %s = %s{}\n"), InPartClassName, HolderName, InPartClassName, InPartClassName);
}

/** Full Verse build after rescanning the changed file (the compiler takes its file list from the asset registry). */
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
 * Record rules for the holder component, registered for as long as the returned scope lives: its editable Verse fields, and those of its
 * part (the same rules apply to subobjects).
 */
static UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules RegisterHolderRules()
{
	return UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules([]() -> const UClass* { return FindLiveClass(HolderName); }, [](const UObject&)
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

static const verse::component* FindComponentByName(const verse::entity& InEntity, FName InName)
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

static FString Describe(const TOptional<double>& InValue)
{
	return InValue.IsSet() ? FString::Printf(TEXT("%.3f"), InValue.GetValue()) : FString(TEXT("<none>"));
}

/** The holder's part object, or null. */
static UObject* GetPart(const UObject& InHolder)
{
	const FObjectProperty* Field = CastField<FObjectProperty>(FindByVerseName(InHolder.GetClass(), "Part"));
	return Field != nullptr ? Field->GetObjectPropertyValue_InContainer(&InHolder) : nullptr;
}

/** The part's Strength as loaded; unset when there is no part. */
static TOptional<double> GetLiveStrength(const UObject* InPart)
{
	const FDoubleProperty* Field = InPart != nullptr ? CastField<FDoubleProperty>(FindByVerseName(InPart->GetClass(), "Strength")) : nullptr;
	return Field != nullptr ? TOptional<double>(Field->GetPropertyValue_InContainer(InPart)) : TOptional<double>();
}

/** The part's Strength in a resolved holder component's payload (the part's nested struct); unset when absent. */
static TOptional<double> GetPayloadStrength(const FEntityMetaDataComposedComponent& InHolder)
{
	const FProperty* PartField = nullptr;
	const void* PartValue = InHolder.FindPayloadValue("Part", &PartField);
	const FStructProperty* PartStruct = CastField<FStructProperty>(PartField);
	const FDoubleProperty* Strength = PartStruct != nullptr ? CastField<FDoubleProperty>(FindByVerseName(PartStruct->Struct, "Strength")) : nullptr;
	return (PartValue != nullptr && Strength != nullptr) ? TOptional<double>(Strength->GetPropertyValue_InContainer(PartValue)) : TOptional<double>();
}

/**
 * The resolved holder component of a loaded entity, from its world's metadata; null when absent. The record is read once the world's metadata
 * is refreshed and its tree flushed, with OutUseScope set: the caller keeps OutUseScope across every use of the record and the component.
 */
static const FEntityMetaDataComposedComponent* ResolveHolder(UWorld& InWorld, const verse::entity& InEntity, FName InComponentName, FAutomationTestBase& InTest, const FEntityMetaDataComposedRecord*& OutRecord, TOptional<UE::EntityMetaData::FMetaDataUseScope>& OutUseScope)
{
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(&InWorld);
	if (!InTest.TestNotNull(TEXT("The world has entity metadata"), WorldMetaData))
	{
		return nullptr;
	}
	WorldMetaData->Refresh();
	const FEntityMetaDataId Id = WorldMetaData->GetStore().FindEntity(FSoftObjectPath(&InEntity));
	InTest.TestTrue(TEXT("The entity is in the metadata"), Id.IsSet());
	const UE::EntityMetaData::Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(&InWorld);
	OutUseScope.Emplace();
	OutRecord = Tree != nullptr ? UE::EntityMetaData::Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(Id)) : nullptr;
	return OutRecord != nullptr ? OutRecord->Components.Find(InComponentName) : nullptr;
}

} // namespace UE::EntityMetaData::Tests::SubObjectClassRename

/**
 * A renamed subobject class that is not a material. Test Verse types: a holder component whose editable field Part holds an instance of a plain Verse
 * class entity_metadata_rename_part (Strength). An entity in a map gets a holder component, Part.Strength 7, saved; the part's value is saved as a
 * nested struct of the fixed nested struct name (GetNestedStructName), and the header names the part's class path.
 * Then entity_metadata_rename_part is renamed (entity_metadata_rename_part_renamed) and Verse rebuilt; the map is loaded again; loading is pinned and
 * the metadata read from the records saved before the rename must give the same.
 * - ClassRedirect: a runtime Type_Class redirect old -> new is registered after the rename (as a renamed native class or a class with
 *   redirect support has); loading keeps the value, and the records follow the redirect: the header's class path leads to the renamed
 *   class, whose generated struct reads the saved value by property name.
 * - NoClassRedirect: no redirect; loading cannot find the old class, and the records must agree with whatever loading does.
 * The test deletes its Verse file and rebuilds at the end.
 */
IMPLEMENT_COMPLEX_AUTOMATION_TEST(FEntityMetaDataSubObjectClassRenameTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.SubObjectClassRename", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
void FEntityMetaDataSubObjectClassRenameTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	for (const TCHAR* Variant : { TEXT("ClassRedirect"), TEXT("NoClassRedirect") })
	{
		OutBeautifiedNames.Add(Variant);
		OutTestCommands.Add(Variant);
	}
}

bool FEntityMetaDataSubObjectClassRenameTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SubObjectClassRename;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the rename of a subobject class (its Verse file is written in that plugin)")))
	{
		return true;
	}
	UTEST_TRUE("The VerseContent plugin's content folder is in the project's plugins", FPaths::DirectoryExists(FPaths::Combine(FPaths::ProjectPluginsDir(), TEXT("VerseContent/Content"))));
	const bool bClassRedirect = Parameters == TEXT("ClassRedirect");
	// Declared first: removed when the test returns, after the closing Verse build and the deletion of the content folder
	const UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules HolderRules = RegisterHolderRules();

	const FString VerseFile = FPaths::Combine(FPaths::ProjectPluginsDir(), TEXT("VerseContent/Content/EntityMetaDataSubObjectRename"), TEXT("entity_metadata_rename_part_types.verse"));
	TArray<FCoreRedirect> AddedClassRedirects;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(false);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		if (!AddedClassRedirects.IsEmpty())
		{
			FCoreRedirects::RemoveRedirectList(AddedClassRedirects, TEXT("EntityMetaDataSubObjectClassRenameTest"));
		}
		if (!IFileManager::Get().DeleteDirectory(*FPaths::GetPath(VerseFile), /*RequireExists*/ false, /*Tree*/ true))
		{
			AddError(FString::Printf(TEXT("The test's Verse folder '%s' could not be deleted"), *FPaths::GetPath(VerseFile)));
		}
		if (!RebuildVerse(VerseFile))
		{
			AddError(TEXT("The closing Verse build failed: the test's Verse classes may still be live"));
		}
	};
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SubObjectRename"));
	const FString Folder = TestContent.GetPackagePath();
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8);

	// Version 1: entity_metadata_rename_part. A file an earlier run left (an editor that crashed or was ended) is deleted before the write
	IFileManager::Get().DeleteDirectory(*FPaths::GetPath(VerseFile), /*RequireExists*/ false, /*Tree*/ true);
	UTEST_TRUE("Verse source v1 written", FFileHelper::SaveStringToFile(TestVerseSource(PartName), *VerseFile));
	UTEST_TRUE("Verse v1 builds", RebuildVerse(VerseFile));
	UClass* HolderClass = FindLiveClass(HolderName);
	UClass* PartClass = FindLiveClass(PartName);
	UTEST_NOT_NULL("The holder component class", HolderClass);
	UTEST_NOT_NULL("The part class", PartClass);
	const FString PartClassPath = PartClass->GetPathName();
	const TArray<const FProperty*> SubObjectFields = UE::EntityMetaData::Generated::GetSubObjectFields(*HolderClass);
	AddInfo(FString::Printf(TEXT("Holder %s, part %s; subobject fields of the holder: %d"), *HolderClass->GetPathName(), *PartClassPath, SubObjectFields.Num()));
	UTEST_EQUAL("The holder's Part is a subobject field (its value is a nested struct)", SubObjectFields.Num(), 1);

	// The map: an entity with a holder component, Part.Strength 7
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(false);
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot).SetEntityName("EMS_Holder"));
	const FName EntityName = Entity->GetFName();
	verse::component* Holder = UE::SceneGraphAPI::CreateComponent(Entity, TSubclassOf<verse::component>(HolderClass));
	UTEST_NOT_NULL("The entity has the holder component", Holder);
	const FName HolderComponentName = Holder->GetFName();
	UObject* Part = GetPart(*Holder);
	UTEST_NOT_NULL("The holder has its part", Part);
	SetDouble("Strength", 7.0, *Part);
	const FString MapPath = Folder / FString::Printf(TEXT("EMS_Map_%s"), *RunId);
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));

	// Before the rename: the map from disk and its metadata
	UEditorLoadingAndSavingUtils::NewBlankMap(false);
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	UTEST_NOT_NULL("Before: the map loaded", World);
	{
		const verse::entity* Loaded = FindInLevel(World, EntityName);
		UTEST_NOT_NULL("Before: the entity loaded", Loaded);
		const FEntityMetaDataComposedRecord* Record = nullptr;
		TOptional<UE::EntityMetaData::FMetaDataUseScope> UseScope;
		const FEntityMetaDataComposedComponent* Composed = ResolveHolder(*World, *Loaded, HolderComponentName, *this, Record, UseScope);
		UTEST_NOT_NULL("Before: the metadata has the holder", Composed);
		AddInfo(FString::Printf(TEXT("Before: payload struct %s"), *GetNameSafe(Composed->Payload.GetScriptStruct())));
		TestEqual(TEXT("Before: the metadata has the part's Strength"), Describe(GetPayloadStrength(*Composed)), FString(TEXT("7.000")));
	}

	// The rename, with the map unloaded; Verse rebuilt
	UEditorLoadingAndSavingUtils::NewBlankMap(false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_TRUE("Verse source v2 written", FFileHelper::SaveStringToFile(TestVerseSource(RenamedPartName), *VerseFile));
	UTEST_TRUE("Verse v2 builds", RebuildVerse(VerseFile));
	UClass* RenamedPartClass = FindLiveClass(RenamedPartName);
	UTEST_NOT_NULL("The renamed part class", RenamedPartClass);
	if (bClassRedirect)
	{
		AddedClassRedirects.Emplace(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(PartClassPath), FCoreRedirectObjectName(RenamedPartClass->GetPathName()));
		FCoreRedirects::AddRedirectList(AddedClassRedirects, TEXT("EntityMetaDataSubObjectClassRenameTest"));
	}
	AddInfo(FString::Printf(TEXT("After (class redirect %d): part class %s -> %s"), bClassRedirect, *PartClassPath, *RenamedPartClass->GetPathName()));

	// The map loaded again: loading, then the metadata read from the records saved before the rename
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	UTEST_NOT_NULL("After: the map loaded", World);
	const verse::entity* Loaded = FindInLevel(World, EntityName);
	UTEST_NOT_NULL("After: the entity loaded", Loaded);
	const verse::component* LoadedHolder = FindComponentByName(*Loaded, HolderComponentName);
	UTEST_NOT_NULL("After: the entity has its holder", LoadedHolder);
	const UObject* LoadedPart = GetPart(*LoadedHolder);
	const FString LoadedStrength = Describe(GetLiveStrength(LoadedPart));
	const FEntityMetaDataComposedRecord* Record = nullptr;
	TOptional<UE::EntityMetaData::FMetaDataUseScope> UseScope;
	const FEntityMetaDataComposedComponent* Composed = ResolveHolder(*World, *Loaded, HolderComponentName, *this, Record, UseScope);
	UTEST_NOT_NULL("After: the metadata has the holder", Composed);
	const FString MetaDataStrength = Describe(GetPayloadStrength(*Composed));
	AddInfo(FString::Printf(TEXT("Result: Part.Strength: loading %s (part class %s), metadata %s (payload struct %s)"), *LoadedStrength, *GetNameSafe(LoadedPart != nullptr ? LoadedPart->GetClass() : nullptr), *MetaDataStrength, *GetNameSafe(Composed->Payload.GetScriptStruct())));
	TestEqual(TEXT("After: the metadata's Part.Strength matches loading"), MetaDataStrength, LoadedStrength);

	// Pinned: what package loading produces today
	if (bClassRedirect)
	{
		TestTrue(TEXT("Loading: the part is of the renamed class"), LoadedPart != nullptr && LoadedPart->GetClass() == RenamedPartClass);
		TestEqual(TEXT("Loading: the part keeps its Strength through the class redirect"), LoadedStrength, FString(TEXT("7.000")));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
