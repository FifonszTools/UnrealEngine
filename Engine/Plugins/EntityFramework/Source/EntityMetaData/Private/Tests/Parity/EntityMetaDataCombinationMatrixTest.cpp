// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "AssetRegistry/AssetData.h"
#include "Assets/AssetTypes.h"
#include "Editor.h"
#include "Engine/World.h"
#include "EntityClassMetaData.h"
#include "EntityMetaDataPackageScan.h"
#include "Read/EntityMetaDataResolve.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "VerseAssetEditorUtils.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "MetaData/MeshComponentMetaData.h"
#include "MetaData/MeshComponentMetaDataInternal.h"
#include "MetaData/MeshMaterialSlots.h"
#include "Misc/PackageName.h"
#include "OverriddenObjectsExternalPackageHelpers.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SceneGraphUtil.h"
#include "MetaData/Read/TransformComponentMetaData.h"
#include "Compose/EntityMetaDataCompose.h"
#include "MetaData/MeshComponentMetaDataReaders.h"
#include "UObject/OverriddenPropertySet.h"
#include "VerseString.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "Entity.h"
#include "EntityMetaDataTestHooksPrivate.h"
#include "Tests/Read/EntityMetaDataComposedStoreDescription.h"
#include "EntityWorldMetaData.h"
#include "HAL/PlatformTime.h"
#include "LevelInstance/LevelInstanceActor.h"
#include "MeshEntityComponent.h"
#include "TransformEntityComponent.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "UObject/CoreRedirects.h"
#include "UObject/ObjectRedirector.h"
#include "UObject/SavePackage.h"

/*
 * The file's own helpers are in Tests::CombinationMatrixTest, not in Tests::CombinationMatrix (EntityMetaDataCombinationMatrix.h): other test
 * files nominate Tests::CombinationMatrix with a using-directive, and in a unity build a helper of this file there would meet their
 * helpers of the same name (FindInLevel, PrefabRootOf, SavePrefab) in one scope.
 */
namespace UE::EntityMetaData::Tests::CombinationMatrixTest
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;

static const TCHAR* const SecondMaterialClassPath = Content::Assets::SecondMaterialClassPath;

/**
 * A material no Verse class is generated for (engine content): the picker gives it a base material wrapper. Not the default surface
 * material, which a slot does not count as an override (FMeshEntityComponentImpl_Mass::NullOutUnassignedDefaultMaterials).
 */
static const TCHAR* const NoClassMaterialPath = TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial");

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Content

static verse::entity* PrefabRootOf(const UEntityPrefab* InPrefab)
{
	return Cast<verse::entity>(InPrefab->GeneratedClass->GetDefaultObject());
}

/** Q's nested child (Q is made from a root whose only child is the instance of P). */
static verse::entity* NestedChildOf(const verse::entity& InEntity)
{
	return FindChildByPrefix(InEntity, TEXT("Nested"));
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

/** Name of the removal placeholder package the engine writes for a removed template child of an externalizing parent. */
static FString RemovePlaceholderPackageName(const verse::entity& InParent, FName InChildName)
{
	return UE::EntityPackage::GetEntityPackageName(&InParent) / (InChildName.ToString() + TEXT("_removed"));
}

using UE::EntityMetaData::Tests::Utils::SavePrefab;

/**
 * Loading's gate for children saved in their own packages: after a load, the entity's OwnedEntities carries an Externalized operation,
 * restored from the saved property tag (PropertyArray.cpp). The metadata gates the removal placeholders on its record's
 * bHasExternalChildren (FEntityMetaDataStore::FindOwnRemovedEntities) instead; the two have to agree.
 */
static bool HasLoadedExternalizedChildren(const verse::entity& InEntity)
{
	const FOverriddenPropertySet* Set = FOverridableManager::Get().GetOverriddenProperties(&InEntity);
	const FProperty* Property = verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetOwnedEntitiesPropertyFName());
	const FOverriddenPropertyNode* Node = Set != nullptr && Property != nullptr ? Set->GetOverriddenPropertyNode(FOverriddenPropertyNodeID(Property)) : nullptr;
	return Node != nullptr && Node->GetSubPropertyNodes().ContainsByPredicate([](const FOverriddenPropertyNode& SubNode) { return SubNode.GetOperation() == EOverriddenPropertyOperation::Externalized; });
}

/**
 * The children of a loaded entity whose children are saved in their own packages that the asset registry alone does not list: what an
 * outliner reading only the registry would miss. Uses the discovery loading uses (FExternalObjectsOverrideHelper::GetExternalObjectOverrides
 * over the entity's package on disk, untagged externals counted as added, as FEntityExternalObjectsOverrideHelper does).
 */
static TArray<FName> ChildrenNotListedByRegistry(const verse::entity& InEntity)
{
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	const UPackage* Package = InEntity.GetPackage();
	const FName PackageOnDisk = !Package->GetLoadedPath().IsEmpty() ? Package->GetLoadedPath().GetPackageFName() : Package->GetFName();
	TArray<FExternalObjectsOverrideHelper::FExternalAsset> Externals;
	FExternalObjectsOverrideHelper::GetExternalObjectOverrides(PackageOnDisk, InEntity.GetPathName(), verse::entity::GetOwnedEntitiesPropertyFName(), /*bInConsiderExternalsWithoutPropertyTagsAsAdded*/ true, /*bOnlyDiskAssets*/ true, Externals);
	TArray<FName> NotListed;
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		const FName Name = Child->GetFName();
		if (!Externals.ContainsByPredicate([Name](const FExternalObjectsOverrideHelper::FExternalAsset& External) { return External.OverrideOperation != EOverriddenPropertyOperation::Remove && External.AssetName == Name; }))
		{
			NotListed.Add(BaseNameOf(Name));
		}
	}
	return NotListed;
}

/////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Observation shared by loading and metadata

/**
 * What a subject renders and holds, observed the same way from a live entity and from metadata, so the two can be compared as text:
 * component classes, mesh, sort priority, the material the Tan slot draws and its parameters, the local translation, and the children.
 */
struct FComboRendered
{
	TArray<FString> Components;

	/** The components' names, by class: compared only against a loaded entity, as loading may rename a component the session did not. */
	TArray<FString> ComponentNames;
	FString MeshClass;
	FString MeshAsset;
	int32 Sort = 0;
	bool bTan = false;
	FString TanMaterial;
	bool bTanHasColor = false;
	double TanR = 0.0;
	double Roughness = 0.0;
	FVector Translation = FVector::ZeroVector;
	TArray<FName> Children;
	TArray<FName> GrandChildren;

	FString ToString(bool bInWithNames = false) const
	{
		TArray<FString> SortedComponents = bInWithNames ? ComponentNames : Components;
		SortedComponents.Sort();
		FString Text = FString::Printf(TEXT("components [%s]"), *FString::Join(SortedComponents, TEXT(", ")));
		if (!MeshClass.IsEmpty())
		{
			Text += FString::Printf(TEXT(", mesh %s (%s, sort %d"), *MeshClass, *MeshAsset, Sort);
			if (bTan)
			{
				Text += FString::Printf(TEXT(", Tan %s"), *TanMaterial);
				Text += bTanHasColor ? FString::Printf(TEXT(" R %.3f"), TanR) : FString::Printf(TEXT(" roughness %.3f"), Roughness);
			}
			Text += TEXT(")");
		}
		Text += FString::Printf(TEXT(", translation (%.1f %.1f %.1f)"), Translation.X, Translation.Y, Translation.Z);
		return Text + FString::Printf(TEXT(", children [%s], template child's children [%s]"), *JoinNames(Children), *JoinNames(GrandChildren));
	}

	static FString JoinNames(TArray<FName> InNames)
	{
		InNames.Sort([](FName A, FName B) { return A.LexicalLess(B); });
		return FString::JoinBy(InNames, TEXT(", "), [](FName Name) { return Name.ToString(); });
	}
};

/** A material's own asset: the parent of a dynamic instance, the material itself otherwise. */
static const UMaterialInterface* BaseMaterialOf(const UMaterialInterface* InMaterial)
{
	while (const UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(InMaterial))
	{
		InMaterial = MID->Parent;
	}
	return InMaterial;
}

/** The Tan parameters a drawn material ends up with: its color parameter's R when it has one, else its roughness. */
static void ReadTanParameters(const UMaterialInterface& InDrawn, FComboRendered& Out)
{
	FLinearColor Color;
	Out.bTanHasColor = InDrawn.GetVectorParameterValue(FHashedMaterialParameterInfo(FName(TEXT("MyColorParam"))), Color);
	if (Out.bTanHasColor)
	{
		Out.TanR = Color.R;
		return;
	}
	float Roughness = 0.0f;
	InDrawn.GetScalarParameterValue(FHashedMaterialParameterInfo(FName(TEXT("Roughness"))), Roughness);
	Out.Roughness = Roughness;
}

/** The base names of an entity's children, and of its template child's children. */
static void ObserveLiveChildren(const verse::entity& InEntity, FName InTemplateChildBase, FComboRendered& Out)
{
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;
	for (TNonNullPtr<verse::entity> Child : InEntity.GetEntities())
	{
		Out.Children.Add(BaseNameOf(Child->GetFName()));
		if (BaseNameOf(Child->GetFName()) == InTemplateChildBase)
		{
			for (TNonNullPtr<verse::entity> GrandChild : Child->GetEntities())
			{
				Out.GrandChildren.Add(BaseNameOf(GrandChild->GetFName()));
			}
		}
	}
}

/**
 * The observation of a live entity (loaded, or a prefab's template). The Tan slot is read from the component's material wrapper: the
 * material it wraps and the parameter values it holds, which are what the runtime builds its dynamic instance from.
 */
static FComboRendered ObserveRendered(const verse::entity& InEntity, FName InTemplateChildBase)
{
	FComboRendered Out;
	for (TNonNullPtr<verse::component> Component : InEntity.GetComponents())
	{
		Out.Components.Add(Component->GetClass()->GetName());
		Out.ComponentNames.Add(FString::Printf(TEXT("%s %s"), *Component->GetClass()->GetName(), *Component->GetName()));
	}
	if (const verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(InEntity))
	{
		Out.MeshClass = Mesh->GetClass()->GetName();
		const UObject* MeshAsset = Mesh->GetUEAsset();
		Out.MeshAsset = GetPathNameSafe(MeshAsset);
		FEntityMetaDataMeshComponentValues Visualization;
		UE::EntityMetaData::Read::ReadLiveMeshComponentValues(*Mesh, Visualization);
		Out.Sort = int32(Visualization.TranslucencySortPriority);
		const int32 SlotIndex = MeshAsset != nullptr ? UE::SceneGraph::MeshMaterialSlots::GetSlotIndex(*MeshAsset, FName(TEXT("Tan"))) : INDEX_NONE;
		if (SlotIndex != INDEX_NONE)
		{
			Out.bTan = true;
			verse::material* Wrapper = Cast<verse::material>(SlotWrapper(*Mesh, "Tan"));
			const UMaterialInterface* Material = Wrapper != nullptr ? Wrapper->Get<UMaterialInterface>() : UE::SceneGraph::MeshMaterialSlots::GetSlotMaterial(*MeshAsset, SlotIndex);
			if (Wrapper != nullptr && Material == nullptr && !Wrapper->MaterialPath.Get().IsEmpty())
			{
				// A wrapper made in memory without its Verse constructor (a slot replaced on a prefab's template) has no asset path until it
				// is loaded, when verse::material::PostLoad resolves it from MaterialPath: observe the material loading will draw.
				Material = Cast<UMaterialInterface>(FSoftObjectPath(VerseStringToFString(Wrapper->MaterialPath.Get())).TryLoad());
			}
			if (Material == nullptr || Material == UMaterial::GetDefaultMaterial(MD_Surface))
			{
				// A wrapper with no material, or with the default surface material, does not override the slot
				// (FMeshEntityComponentImpl_Mass::BuildOverrideMaterialsFragment): the mesh draws its own
				Material = UE::SceneGraph::MeshMaterialSlots::GetSlotMaterial(*MeshAsset, SlotIndex);
			}
			Out.TanMaterial = GetPathNameSafe(Material);
			const bool bWrapperHasColor = Wrapper != nullptr && FindByVerseName(Wrapper->GetClass(), "MyColorParam") != nullptr;
			const bool bWrapperHasRoughness = Wrapper != nullptr && FindByVerseName(Wrapper->GetClass(), "Roughness") != nullptr;
			if (bWrapperHasColor)
			{
				Out.bTanHasColor = true;
				Out.TanR = GetStructMemberValue(*Wrapper, "MyColorParam", "R");
			}
			else if (bWrapperHasRoughness)
			{
				Out.Roughness = GetDoubleValue(*Wrapper, "Roughness");
			}
			else if (Material != nullptr)
			{
				// No wrapper, or a base wrapper with no parameters: the material draws with its own values
				ReadTanParameters(*Material, Out);
			}
		}
	}
	if (const verse::transform_component* Transform = FindComponent<verse::transform_component>(InEntity))
	{
		Out.Translation = Transform->GetLocalFTransform().GetTranslation();
	}
	ObserveLiveChildren(InEntity, InTemplateChildBase, Out);
	return Out;
}

/**
 * The observation of an entity from metadata alone: its resolved record (component classes from the component nodes' types, mesh,
 * visualization, slot materials, local transform) and its resolved children, through the readers a consumer uses.
 */
static FComboRendered ObserveComboFromMetaData(const UE::EntityMetaData::Read::FResolvedEntityTree& InTree, UE::EntityMetaData::Read::FResolvedEntityId InEntity, FName InTemplateChildBase)
{
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	FComboRendered Out;
	const UE::EntityMetaData::FMetaDataUseScope UseScope;
	if (const FEntityMetaDataComposedRecord* Record = UE::EntityMetaData::Read::FindComposedRecord(InTree, InEntity))
	{
		TArray<TPair<FName, FTopLevelAssetPath>> Components;
		Read::GetComponentClasses(*Record, Components);
		for (const TPair<FName, FTopLevelAssetPath>& Component : Components)
		{
			Out.Components.Add(Component.Value.GetAssetName().ToString());
			Out.ComponentNames.Add(FString::Printf(TEXT("%s %s"), *Component.Value.GetAssetName().ToString(), *Component.Key.ToString()));
		}
		if (!UE::EntityMetaData::Tests::Utils::GetMeshComponentClassOfRecord(*Record).IsNull())
		{
			Out.MeshClass = UE::EntityMetaData::Tests::Utils::GetMeshComponentClassOfRecord(*Record).GetAssetName().ToString();
			const FSoftObjectPath MeshPath = UE::EntityMetaData::Read::GetMeshAssetPathFromRecord(*Record);
			Out.MeshAsset = MeshPath.IsNull() ? TEXT("None") : MeshPath.ToString();
			FEntityMetaDataMeshComponentValues Visualization;
			if (UE::EntityMetaData::Read::BuildMeshComponentValues(*Record, Visualization))
			{
				Out.Sort = int32(Visualization.TranslucencySortPriority);
			}
			const UObject* MeshAsset = MeshPath.TryLoad();
			const int32 SlotIndex = MeshAsset != nullptr ? UE::SceneGraph::MeshMaterialSlots::GetSlotIndex(*MeshAsset, FName(TEXT("Tan"))) : INDEX_NONE;
			if (SlotIndex != INDEX_NONE)
			{
				Out.bTan = true;
				TArray<TObjectPtr<UMaterialInterface>> Materials;
				UE::EntityMetaData::Tests::Utils::BuildRecordMaterials(*Record, *MeshAsset, nullptr, Materials);
				const UMaterialInterface* Drawn = Materials.IsValidIndex(SlotIndex) && Materials[SlotIndex] != nullptr ? Materials[SlotIndex].Get() : UE::SceneGraph::MeshMaterialSlots::GetSlotMaterial(*MeshAsset, SlotIndex);
				Out.TanMaterial = GetPathNameSafe(BaseMaterialOf(Drawn));
				if (Drawn != nullptr)
				{
					ReadTanParameters(*Drawn, Out);
				}
			}
		}
		FEntityMetaDataTransformComponentValues Local;
		if (UE::EntityMetaData::Read::BuildTransformComponentValues(*Record, Local))
		{
			Out.Translation = Local.LocalTransform.GetTranslation();
		}
	}

	InTree.ForEachChild(InEntity, [&InTree, InTemplateChildBase, &Out](Read::FResolvedEntityId Child)
	{
		Out.Children.Add(BaseNameOf(InTree.GetName(Child)));
		if (BaseNameOf(InTree.GetName(Child)) == InTemplateChildBase)
		{
			InTree.ForEachChild(Child, [&InTree, &Out](Read::FResolvedEntityId GrandChild)
			{
				Out.GrandChildren.Add(BaseNameOf(InTree.GetName(GrandChild)));
			});
		}
	});
	return Out;
}

/**
 * A prefab level observed from its class metadata template store: the prefab's root, or its nested child. False when the class has no
 * metadata or no such entity.
 */
static bool ObserveTemplateFromMetaData(const UEntityPrefab& InPrefab, bool bInNestedChild, UEntityClassMetaData& InClassMetaData, FName InTemplateChildBase, FComboRendered& Out)
{
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	const FEntityClassMetaData* Class = InClassMetaData.FindOrLoad(FTopLevelAssetPath(InPrefab.GeneratedClass.Get()));
	if (Class == nullptr || Class->Templates.Num() == 0)
	{
		return false;
	}
	// The template store read through a resolved entity tree of its own
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Class->Templates, &InClassMetaData);
	const Read::FResolvedEntityId Root = Tree->FindByStoreEntity(UE::EntityMetaData::Tests::Utils::FindFirstRoot(Class->Templates));
	if (!Root.IsSet())
	{
		return false;
	}
	if (!bInNestedChild)
	{
		Out = ObserveComboFromMetaData(*Tree, Root, InTemplateChildBase);
		return true;
	}
	Read::FResolvedEntityId Nested;
	Tree->ForEachChild(Root, [&Tree, &Nested](Read::FResolvedEntityId Child)
	{
		if (!Nested.IsSet() && BaseNameOf(Tree->GetName(Child)).ToString().StartsWith(TEXT("Nested")))
		{
			Nested = Child;
		}
	});
	if (Nested.IsSet())
	{
		Out = ObserveComboFromMetaData(*Tree, Nested, InTemplateChildBase);
		return true;
	}
	return false;
}

/** One case's objects and findings while the group runs. */
struct FComboRun
{
	FComboCase Case;
	UEntityPrefab* P = nullptr;
	UEntityPrefab* Q = nullptr;
	FName InstanceName;

	/** The subject's object path in the map, to find it among the map's metadata. */
	FString SubjectPath;

	/** The subject observed from the map's metadata, read without loading the map. */
	FComboRendered FromMetaData;
	bool bFoundInMetaData = false;

	/** Whether the subject has a record of its own in the map's metadata, and what its record says about where its children are saved. */
	bool bHasOwnRecord = false;
	bool bRecordHasExternalChildren = false;

	/** Where metadata disagrees with loading or with the live prefab levels. */
	TArray<FString> MetaDataMismatches;
};

/**
 * A slot wrapper of a slot replacement, made on InMesh the way the edit kind says: SlotReplace as the details panel picker does it
 * (UE::VerseAssetsEditor::NewVerseAsset with the material's generated class: initialized from the asset's registry data, its asset set,
 * every property overridden),
 * SlotReplaceRaw by a bare NewObject (the Verse constructor does not run, so the asset path stays unresolved in memory until loading takes
 * the class's MaterialPath), SlotReplaceBaseSetPath as the C++ helpers make one (mesh_component::SetMaterialsFromUEMeshComponent: a base
 * verse::material and SetAssetPath, whose override is not recorded), SlotReplaceBasePicked as the picker makes one for a material with no
 * generated class (VerseAssetCustomizationBasePrivate::TryParsePickedAsset falls back to the base class).
 */
static UObject* MakeSlotWrapper(EComboEdit InEdit, verse::mesh_component& InMesh, const FComboContent& InContent)
{
	switch (InEdit)
	{
	case EComboEdit::SlotReplace:
		return UE::VerseAssetsEditor::NewVerseAsset(&InMesh, InContent.SecondMaterialClass, FAssetData(FSoftObjectPath(InContent.SecondMaterialAsset).TryLoad()));
	case EComboEdit::SlotReplaceRaw:
		return NewObject<UObject>(&InMesh, const_cast<UClass*>(InContent.SecondMaterialClass), NAME_None, RF_Transactional | InMesh.GetMaskedFlags(RF_Public | RF_ArchetypeObject));
	case EComboEdit::SlotReplaceBaseSetPath:
	{
		verse::material* Material = NewObject<verse::material>(&InMesh, NAME_None, RF_Transactional | InMesh.GetMaskedFlags(RF_Public | RF_ArchetypeObject));
		Material->SetAssetPath(InContent.SecondMaterialAsset);
		return Material;
	}
	case EComboEdit::SlotReplaceBasePicked:
		return UE::VerseAssetsEditor::NewVerseAsset(&InMesh, verse::material::StaticClass(), FAssetData(FSoftObjectPath(InContent.NoClassMaterialAsset).TryLoad()));
	default:
		return nullptr;
	}
}

/** The subject of a case in the level: the instance, or its nested child. */
static verse::entity* ComboSubject(UWorld* InWorld, const FComboRun& InRun)
{
	verse::entity* Instance = FindInLevel(InWorld, InRun.InstanceName);
	return Instance != nullptr && InRun.Case.Chain == EComboChain::Nested ? NestedChildOf(*Instance) : Instance;
}

/** Records a mismatch between a metadata observation and a live one, when they differ; component names only when bInWithNames. */
static void CompareRendered(const TCHAR* InWhat, const FComboRendered& InFromMetaData, const FComboRendered& InLive, FComboRun& OutRun, bool bInWithNames = false)
{
	const FString MetaDataText = InFromMetaData.ToString(bInWithNames);
	const FString LiveText = InLive.ToString(bInWithNames);
	if (MetaDataText != LiveText)
	{
		OutRun.MetaDataMismatches.Add(FString::Printf(TEXT("%s\n    metadata: %s\n    live:     %s"), InWhat, *MetaDataText, *LiveText));
	}
}

/**
 * Everything a case's prefab level P is built from, and nothing else: P is built from this key alone (the builder takes only the key), so
 * the cases whose keys are equal share one P instead of building the same prefab again. Of() is the one place that decides which fields of
 * a case reach P: P's own edits, the children layout, the room P makes for a component a derived level adds, and P's later edit. A field a
 * key leaves out cannot reach the prefab, since the builder has no other input; a field the key holds without need only costs sharing.
 */
struct FComboPKey
{
	/** P's own edits, in application order. */
	TArray<EComboEdit> Edits;
	bool bExternal = false;

	/** A level adds a component (ComponentAdd, ComponentAddNameTakenLater): P removes the base prefab's rotate_self. */
	bool bRemoveRotateSelf = false;

	/** A level adds a mesh under a name P takes later (ComponentAddNameTakenLater): P removes its mesh, and its later edit takes the name. */
	bool bNameTakenLater = false;
	bool bLateNameTakenByMesh = false;
	bool bLate = false;
	bool bLateRemoveMesh = false;
	bool bLateReclassMesh = false;
	bool bLateMeshOtherName = false;

	/** P's later edit removes the template child (FComboCase::bLateRemoveChild with bLate), externalized first with bLateRemoveChildExternal. */
	bool bLateRemoveChild = false;
	bool bLateRemoveChildExternal = false;

	static FComboPKey Of(const FComboCase& InCase)
	{
		FComboPKey Key;
		for (const FComboEditAt& EditAt : InCase.Ordered())
		{
			if (EditAt.Level == EComboLevel::Prefab)
			{
				Key.Edits.Add(EditAt.Edit);
			}
		}
		Key.bExternal = InCase.bExternal;
		Key.bRemoveRotateSelf = InCase.HasEdit(EComboEdit::ComponentAdd) || InCase.HasEdit(EComboEdit::ComponentAddNameTakenLater);
		Key.bNameTakenLater = InCase.HasEdit(EComboEdit::ComponentAddNameTakenLater);
		Key.bLateNameTakenByMesh = InCase.bLateNameTakenByMesh;
		Key.bLate = InCase.bLate;
		Key.bLateRemoveMesh = InCase.bLateRemoveMesh;
		Key.bLateReclassMesh = InCase.bLateReclassMesh;
		Key.bLateMeshOtherName = InCase.bLateMeshOtherName;
		Key.bLateRemoveChild = InCase.bLate && InCase.bLateRemoveChild;
		Key.bLateRemoveChildExternal = Key.bLateRemoveChild && InCase.bLateRemoveChildExternal;
		return Key;
	}

	/** The edits of P as a case of their own, for the edit code shared with the other levels (its labels name the key). */
	FComboCase ToEditCase() const
	{
		FComboCase Case;
		for (EComboEdit Edit : Edits)
		{
			Case.Edits.Add({ EComboLevel::Prefab, Edit });
		}
		Case.bExternal = bExternal;
		Case.bLateNameTakenByMesh = bLateNameTakenByMesh;
		return Case;
	}

	FString ToString() const
	{
		FString Text = TEXT("P");
		for (EComboEdit Edit : Edits)
		{
			Text += FString::Printf(TEXT("_%s"), ComboEditName(Edit));
		}
		return Text + FString::Printf(TEXT("|ext %d|room %d %d|bymesh %d|late %d %d %d %d|lrc %d %d"), bExternal ? 1 : 0, bRemoveRotateSelf ? 1 : 0, bNameTakenLater ? 1 : 0, bLateNameTakenByMesh ? 1 : 0, bLate ? 1 : 0, bLateRemoveMesh ? 1 : 0, bLateReclassMesh ? 1 : 0, bLateMeshOtherName ? 1 : 0, bLateRemoveChild ? 1 : 0, bLateRemoveChildExternal ? 1 : 0);
	}
};

/** Everything a case's prefab level Q is built from (with its P), and nothing else; see FComboPKey. */
struct FComboQKey
{
	FComboPKey P;

	/** Q's own edits (made on its nested child), in application order. */
	TArray<EComboEdit> Edits;

	/** Q's later removal of its nested child's template child (FComboCase::LateRemoveChildAt Q), externalized first with bLateRemoveChildExternal. */
	bool bLateRemoveChild = false;
	bool bLateRemoveChildExternal = false;

	static FComboQKey Of(const FComboCase& InCase)
	{
		FComboQKey Key;
		Key.P = FComboPKey::Of(InCase);
		for (const FComboEditAt& EditAt : InCase.Ordered())
		{
			if (EditAt.Level == EComboLevel::NestingPrefab)
			{
				Key.Edits.Add(EditAt.Edit);
			}
		}
		Key.bLateRemoveChild = InCase.bLateRemoveChild && InCase.LateRemoveChildAt == EComboLevel::NestingPrefab;
		Key.bLateRemoveChildExternal = Key.bLateRemoveChild && InCase.bLateRemoveChildExternal;
		return Key;
	}

	/** The edits of Q as a case of their own, for the edit code shared with the other levels (its labels name the key). */
	FComboCase ToEditCase() const
	{
		FComboCase Case;
		Case.Chain = EComboChain::Nested;
		for (EComboEdit Edit : Edits)
		{
			Case.Edits.Add({ EComboLevel::NestingPrefab, Edit });
		}
		Case.bExternal = P.bExternal;
		Case.bLateNameTakenByMesh = P.bLateNameTakenByMesh;
		return Case;
	}

	FString ToString() const
	{
		FString Text = P.ToString() + TEXT("|Q");
		for (EComboEdit Edit : Edits)
		{
			Text += FString::Printf(TEXT("_%s"), ComboEditName(Edit));
		}
		return Text + FString::Printf(TEXT("|lrc %d %d"), bLateRemoveChild ? 1 : 0, bLateRemoveChildExternal ? 1 : 0);
	}
};

/**
 * Checks that every case sharing a prefab reads the same metadata of the prefab (or the same live level): the first case's InFingerprint is
 * kept, and a later case whose InFingerprint differs gets a mismatch, which fails that case. InWhat names the level and the moment.
 */
static void CheckSharedPrefab(const UEntityPrefab& InPrefab, const TCHAR* InWhat, const FString& InFingerprint, TMap<const UEntityPrefab*, FString>& InOutSeen, FComboRun& OutRun)
{
	if (const FString* First = InOutSeen.Find(&InPrefab))
	{
		if (*First != InFingerprint)
		{
			OutRun.MetaDataMismatches.Add(FString::Printf(TEXT("%s: the shared prefab '%s' differs from what an earlier case sharing it read\n    this case: %s\n    earlier:   %s"), InWhat, *InPrefab.GetName(), *InFingerprint, **First));
		}
	}
	else
	{
		InOutSeen.Add(&InPrefab, InFingerprint);
	}
}

} // namespace UE::EntityMetaData::Tests::CombinationMatrixTest

/** The group runner of the combination matrix tests (one group per command), shared by the default groups and the pairwise ones. */
class FEntityMetaDataCombinationMatrixTestBase : public FAutomationTestBase
{
public:
	FEntityMetaDataCombinationMatrixTestBase(const FString& InName, const bool bInComplexTask)
		: FAutomationTestBase(InName, bInComplexTask)
	{
	}

protected:
	/** Builds every case of the group InParameters in one map, then checks each against loading and against the metadata. */
	bool RunGroup(const FString& InParameters);
};

/**
 * Combination matrix: edit level x edit kind x children layout x timing, built by code, each case checked against loading and against the
 * metadata of the current implementation (axes and oracle in EntityMetaDataCombinationMatrix.h).
 *
 * The levels: P is a prefab derived from the truck prefab the group makes first (MakeTruckPrefab); Q is a prefab made from a root holding
 * an instance of P, whose edits are made on that nested child in the prefab; I is the instance placed in the map (chain Flat places an
 * instance of P, chain Nested an instance of Q).
 *
 * Commands:
 * - one group per edit kind (Value, StructMember, SlotReplace, SlotReplaceRaw, SlotReplaceBaseSetPath, SlotReplaceBasePicked,
 *   ComponentAdd, ComponentRemove, ComponentReplace, ComponentReplaceSameName, ComponentAddNameTakenLater, ChildAdd, ChildRemove, Transform);
 * - the pairwise groups (Pairs_PP, Pairs_PQ, Pairs_PI, Pairs_QQ, Pairs_QI, Pairs_II: every applicable ordered pair of edits at two levels,
 *   with and without P's later edit; the base wrapper replacements, the replacement under the same name and the add under a name P takes
 *   later are not paired), a test of their own in the stress filter (Parity.CombinationPairs);
 * - LateRemoveMesh: P's later edit removes P's mesh, under each mesh edit at a derived level, and under an instance's Components array
 *   overridden whole;
 * - LateReclassMesh: P's later edit changes the class of the mesh P added, under a value set at a derived level;
 * - LateRemoveChild: a level that the overriding level inherits from removes the overridden template child later (P in its later edit, or
 *   Q in one of its own), after which only the removing prefab is saved again;
 * - Smoke: 139 named cases spanning all of the commands, the iterating tier;
 * - SmokeOnly: the Smoke cases that no other group holds (MakeSmokeOnlyCases), so that the other groups and SmokeOnly together run every
 *   case of the matrix, Smoke's included: a full run leaves Smoke out.
 *
 * Each group builds all its cases in one map. A prefab level is built from its sharing key alone (FComboPKey, FComboQKey) and shared by
 * the cases whose keys are equal; every case sharing a prefab must read the same prefab, live while the cases are built and from its class
 * metadata after each save, or the case fails. Edits at P, Q or the instance; children inline or saved as external files at the edit
 * level; with or without P's later edit (sort priority, Tan color R or roughness, translation, a child, a grandchild under the template
 * child), after which only P is saved again. Checks per case:
 * - Loading: the reloaded subject equals the expectation from the override semantics alone (ExpectCombo), so a change in loading fails here.
 * - Metadata vs loading: after P's later saves, the map is read without loading it (package scan with class metadata, then composed), and
 *   the subject observed from that metadata (render inputs, component classes and names, children and the template child's children) equals
 *   the same observation of the reloaded subject.
 * - Per level: P's root from its class metadata template store equals P's live root, before and after P's later edit; Q's nested child from
 *   Q's template store equals Q's live nested child. Component names are left out: a live level is the session's, which loading may rename.
 * - Externalized cases: the edit level really saves its children as external files (its own child in another package, a removal placeholder
 *   package for a removed template child). For a removal made after the first save (_PostSave), the owner's package is neither dirtied nor
 *   saved again, so the placeholder is the only saved trace of the removal.
 * A case whose metadata disagrees with loading fails.
 *
 * Requires the plugins of the truck content (HasTruckContentPlugins: the tests' mesh classes and the second material's class in the
 * VerseContent plugin among others). The externalized cases need one file per entity for instances and
 * prefabs, which the saving test settings turn on (with the package offset table, as for every metadata test). Content goes in a folder of
 * its own per run (FScopedTestContentFolder), deleted at the end. In a project without those plugins the test logs that and passes.
 */
IMPLEMENT_CUSTOM_COMPLEX_AUTOMATION_TEST(FEntityMetaDataCombinationMatrixTest, FEntityMetaDataCombinationMatrixTestBase, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.Combinations", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
void FEntityMetaDataCombinationMatrixTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	using namespace UE::EntityMetaData::Tests::CombinationMatrixTest;
	OutBeautifiedNames.Add(TEXT("Smoke"));
	OutTestCommands.Add(TEXT("Smoke"));
	OutBeautifiedNames.Add(TEXT("SmokeOnly"));
	OutTestCommands.Add(TEXT("SmokeOnly"));
	OutBeautifiedNames.Add(TEXT("LateRemoveMesh"));
	OutTestCommands.Add(TEXT("LateRemoveMesh"));
	OutBeautifiedNames.Add(TEXT("LateReclassMesh"));
	OutTestCommands.Add(TEXT("LateReclassMesh"));
	OutBeautifiedNames.Add(TEXT("LateRemoveChild"));
	OutTestCommands.Add(TEXT("LateRemoveChild"));
	for (EComboEdit Edit : AllComboEdits)
	{
		OutBeautifiedNames.Add(ComboEditName(Edit));
		OutTestCommands.Add(ComboEditName(Edit));
	}
}

bool FEntityMetaDataCombinationMatrixTest::RunTest(const FString& Parameters)
{
	return RunGroup(Parameters);
}

/**
 * The case lists of the combination matrix, built without any content: every case of a full group (the late groups, the edit kind groups,
 * the pairwise groups; MakeFullGroupCommands) has a name no other full group uses, so no case is built and checked twice in a full run, and
 * every Smoke case is in a full group or in SmokeOnly, so a full run that leaves Smoke out still checks every Smoke case. SmokeOnly holds no
 * case of a full group. The counts are logged.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataCombinationCasesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.CombinationCases", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataCombinationCasesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::CombinationMatrix;
	TMap<FString, FString> GroupByCase;
	int32 NumFullCases = 0;
	for (const FString& Command : MakeFullGroupCommands())
	{
		const TArray<FComboCase> Cases = MakeCasesForCommand(Command);
		TestTrue(*FString::Printf(TEXT("Group %s has cases"), *Command), Cases.Num() > 0);
		for (const FComboCase& Case : Cases)
		{
			++NumFullCases;
			const FString Name = Case.Name();
			if (const FString* Other = GroupByCase.Find(Name))
			{
				AddError(FString::Printf(TEXT("Case %s is in two full groups: %s and %s"), *Name, **Other, *Command));
				continue;
			}
			GroupByCase.Add(Name, Command);
		}
	}
	const TArray<FComboCase> SmokeOnly = MakeSmokeOnlyCases();
	TSet<FString> SmokeOnlyNames;
	for (const FComboCase& Case : SmokeOnly)
	{
		SmokeOnlyNames.Add(Case.Name());
		TestFalse(*FString::Printf(TEXT("SmokeOnly case %s is in no full group"), *Case.Name()), GroupByCase.Contains(Case.Name()));
	}
	const TArray<FComboCase> Smoke = MakeSmokeCases();
	for (const FComboCase& Case : Smoke)
	{
		TestTrue(*FString::Printf(TEXT("Smoke case %s is in a full group or in SmokeOnly"), *Case.Name()), GroupByCase.Contains(Case.Name()) || SmokeOnlyNames.Contains(Case.Name()));
	}
	TArray<FString> SmokeOnlyList = SmokeOnlyNames.Array();
	SmokeOnlyList.Sort();
	AddInfo(FString::Printf(TEXT("%d cases in %d full groups; Smoke %d cases, %d of them in SmokeOnly: %s"), NumFullCases, MakeFullGroupCommands().Num(), Smoke.Num(), SmokeOnly.Num(), *FString::Join(SmokeOnlyList, TEXT(", "))));
	return true;
}

/**
 * The pairwise groups of the combination matrix (Pairs_PP, Pairs_PQ, Pairs_PI, Pairs_QQ, Pairs_QI, Pairs_II; see Parity.Combinations), in
 * the stress filter: they are the long tier, run on demand (the manual tier) rather than with every engine test run.
 */
IMPLEMENT_CUSTOM_COMPLEX_AUTOMATION_TEST(FEntityMetaDataCombinationPairsTest, FEntityMetaDataCombinationMatrixTestBase, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.CombinationPairs", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
void FEntityMetaDataCombinationPairsTest::GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const
{
	using namespace UE::EntityMetaData::Tests::CombinationMatrixTest;
	for (const TPair<EComboLevel, EComboLevel>& Pair : ComboLevelPairs)
	{
		OutBeautifiedNames.Add(ComboPairsCommand(Pair));
		OutTestCommands.Add(ComboPairsCommand(Pair));
	}
}

bool FEntityMetaDataCombinationPairsTest::RunTest(const FString& Parameters)
{
	return RunGroup(Parameters);
}

bool FEntityMetaDataCombinationMatrixTestBase::RunGroup(const FString& InParameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::CombinationMatrixTest;
	using namespace UE::EntityMetaData;
	using UE::EntityMetaData::Tests::GymLookup::BaseNameOf;

	// SaveOwnedDirtyPackages saves the map before the content packages, so the map's save composes the instances of the Q prefabs, and the
	// entities based on them, while those prefabs are still unsaved: each is reported not usable (BaseUnavailable, with TemplateChildMissing
	// when its template child is not found either) until the Q prefabs are saved right after. The number depends on the group's cases
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	// A prefab compile replaces the template entities saved in packages of their own, which marks those packages deleted in the editor (their
	// last asset deleted, FAssetRegistryModule::AssetDeleted); the save then writes their files again, and the asset registry reports each
	// one as modified on disk when the directory watcher sees it. Only the cases that externalize children do this, and the watcher decides
	// when, so any number
	AddExpectedMessagePlain(TEXT("package was marked as deleted in editor, but has been modified on disk"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	UE::EntityMetaData::Tests::Utils::ExpectSaveMoveFileRetries(*this);

	const double StartTime = FPlatformTime::Seconds();
	const TArray<FComboCase> Cases = MakeCasesForCommand(InParameters);
	if (!TestTrue(*FString::Printf(TEXT("Group %s has cases"), *InParameters), Cases.Num() > 0))
	{
		return false;
	}
	for (const FComboCase& Case : Cases)
	{
		TestTrue(*FString::Printf(TEXT("%s can be applied"), *Case.Name()), CanApplyCombo(Case));
	}
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, *FString::Printf(TEXT("Combinations_%s"), *InParameters));
	const FString Folder = TestContent.GetPackagePath();
	const UEntityPrefab* BasePrefab = UE::EntityMetaData::Tests::Content::PrepareTruckPrefab(*this, Folder);
	if (BasePrefab == nullptr)
	{
		return true;
	}
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UClass* SecondMaterialClass = LoadObject<UClass>(nullptr, SecondMaterialClassPath);
	if (!TestNotNull(TEXT("Class metadata"), ClassMetaData) || !TestNotNull(TEXT("Base prefab"), BasePrefab) || !TestNotNull(TEXT("Second material class"), SecondMaterialClass))
	{
		return false;
	}
	FComboContent Content;
	Content.SecondMaterialClass = SecondMaterialClass;
	Content.SecondMaterialAsset = VerseStringToFString(CastChecked<verse::material>(SecondMaterialClass->GetDefaultObject())->MaterialPath.Get());
	Content.NoClassMaterialAsset = NoClassMaterialPath;
	if (!TestFalse(TEXT("The second material class names its material"), Content.SecondMaterialAsset.IsEmpty()) || !TestNotNull(TEXT("The material with no generated class"), LoadObject<UMaterialInterface>(nullptr, NoClassMaterialPath)))
	{
		return false;
	}
	for (TObjectIterator<UClass> It; It; ++It)
	{
		if (It->IsChildOf(verse::material::StaticClass()) && !It->HasAnyClassFlags(CLASS_NewerVersionExists))
		{
			const FString ClassMaterial = VerseStringToFString(CastChecked<verse::material>(It->GetDefaultObject())->MaterialPath.Get());
			TestFalse(*FString::Printf(TEXT("No generated material class (%s) is made for '%s'"), *It->GetName(), NoClassMaterialPath), ClassMaterial == NoClassMaterialPath);
		}
	}

	// Part of prefab names, which must be Verse identifiers: the short form's "-" is not allowed
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8).Replace(TEXT("-"), TEXT("_"));

	const verse::entity* BaseRoot = PrefabRootOf(BasePrefab);
	const verse::mesh_component* BaseMesh = FindComponent<verse::mesh_component>(*BaseRoot);
	UClass* RotateSelfClass = nullptr;
	FName RotateSelfName;
	for (TNonNullPtr<verse::component> Component : BaseRoot->GetComponents())
	{
		if (Component->GetClass()->GetName().Contains(TEXT("rotate_self")))
		{
			RotateSelfClass = Component->GetClass();
			RotateSelfName = Component->GetFName();
		}
	}
	TArray<FName> BaseChildren;
	for (TNonNullPtr<verse::entity> Child : BaseRoot->GetEntities())
	{
		BaseChildren.Add(Child->GetFName());
	}
	if (!TestNotNull(TEXT("Template mesh"), BaseMesh) || !TestNotNull(TEXT("Template rotate_self"), RotateSelfClass) || !TestTrue(TEXT("Template has a child"), BaseChildren.Num() > 0))
	{
		return false;
	}
	UClass* MeshClass = BaseMesh->GetClass();
	const FName TemplateChild = BaseChildren[0];
	const FName TemplateChildBase = BaseNameOf(TemplateChild);
	// Another mesh class, for the component replace: the tests' second mesh (SM_TestTruckAlt)
	UClass* OtherMeshClass = LoadObject<UClass>(nullptr, UE::EntityMetaData::Tests::Content::Assets::TruckAltMeshClassPath);
	if (!TestNotNull(TEXT("Another mesh class"), OtherMeshClass))
	{
		return false;
	}
	Content.OtherMeshClass = OtherMeshClass;
	Content.RotateSelfName = RotateSelfName;
	ObserveMesh(*MeshClass->GetDefaultObject<verse::mesh_component>(), MeshClass, Content.TemplateMeshDefaults);
	const FComboObserved BaseObserved = ObserveCombo(*BaseRoot, MeshClass, TemplateChild);
	UE_LOGF(LogTemp, Display, "[ComboMatrix] %ls: %d cases; base %ls; other mesh class %ls; second material %ls", *InParameters, Cases.Num(), *BaseObserved.ToString(), *OtherMeshClass->GetName(), *Content.SecondMaterialAsset);

	// The case's edits at one level, applied to the entity at that level
	auto ApplyEdits = [&](const FComboCase& Case, EComboLevel Level, verse::entity& Entity)
	{
		for (const FComboEditAt& EditAt : Case.Ordered())
		{
			if (EditAt.Level != Level)
			{
				continue;
			}
			const FString Label = FString::Printf(TEXT("%s: %s at %s"), *Case.Name(), ComboEditName(EditAt.Edit), ComboLevelName(Level));
			if (Case.bExternal && IsChildEdit(EditAt.Edit))
			{
				UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(&Entity, true);
			}
			verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(Entity);
			switch (EditAt.Edit)
			{
			case EComboEdit::Value:
				SetInt64("TranslucencySortPriority", FComboValues::EditSort(Level), *Mesh);
				break;
			case EComboEdit::StructMember:
				SetStructMember("MyColorParam", "R", FComboValues::EditR(Level), *SlotWrapper(*Mesh, "Tan"));
				break;
			case EComboEdit::SlotReplace:
			case EComboEdit::SlotReplaceRaw:
			case EComboEdit::SlotReplaceBaseSetPath:
			case EComboEdit::SlotReplaceBasePicked:
			{
				const FObjectProperty* TanSlot = CastFieldChecked<FObjectProperty>(FindByVerseName(Mesh->GetClass(), "Tan"));
				UObject* NewWrapper = MakeSlotWrapper(EditAt.Edit, *Mesh, Content);
				EditLikeDetailsPanel({ TanSlot }, [&]() { TanSlot->SetObjectPropertyValue_InContainer(Mesh, NewWrapper); }, *Mesh);
				if (IsSlotReplaceWithParameters(EditAt.Edit))
				{
					SetDouble("Roughness", FComboValues::EditRoughness(Level), *NewWrapper);
				}
				break;
			}
			case EComboEdit::ComponentAdd:
				TestNotNull(*(Label + TEXT(": rotate_self added")), UE::SceneGraphAPI::CreateComponent(&Entity, TSubclassOf<verse::component>(RotateSelfClass)));
				break;
			case EComboEdit::ComponentRemove:
				TestTrue(*(Label + TEXT(": mesh removed")), UE::SceneGraphAPI::RemoveComponent(&Entity, Mesh));
				break;
			case EComboEdit::ComponentReplace:
				TestTrue(*(Label + TEXT(": mesh removed")), UE::SceneGraphAPI::RemoveComponent(&Entity, Mesh));
				TestNotNull(*(Label + TEXT(": other mesh added")), UE::SceneGraphAPI::CreateComponent(&Entity, TSubclassOf<verse::component>(OtherMeshClass)));
				break;
			case EComboEdit::ComponentReplaceSameName:
			{
				// Destroying renames the mesh out of the way (TRASH_), which frees its name for one of another class. The editor gives that
				// name to a class of another package with the same short name (Parity.ComponentClassConflict); the test names it itself
				const FName MeshName = Mesh->GetFName();
				TestTrue(*(Label + TEXT(": mesh destroyed")), UE::SceneGraphAPI::DestroyComponent(&Entity, Mesh));
				verse::component* Other = NewObject<verse::component>(&Entity, OtherMeshClass, MeshName, RF_Transactional | Entity.GetMaskedFlags(RF_Public | RF_ArchetypeObject));
				TestTrue(*(Label + TEXT(": other mesh added under the mesh's name")), UE::SceneGraphAPI::AddComponent(&Entity, Other) && Other->GetFName() == MeshName);
				break;
			}
			case EComboEdit::ComponentAddNameTakenLater:
			{
				// A mesh of the template's mesh class under rotate_self's name, which P removed and takes again in its later edit (the editor
				// picks such a name only for two classes of the same short name, Parity.ComponentClassConflict), with its own sort and its Tan
				// slot replaced with its own roughness; or under a name no prefab has, which P takes later with a mesh (bLateNameTakenByMesh)
				const FName AddedName = Case.bLateNameTakenByMesh ? ComboTakenLaterName() : RotateSelfName;
				verse::mesh_component* Added = NewObject<verse::mesh_component>(&Entity, MeshClass, AddedName, RF_Transactional | Entity.GetMaskedFlags(RF_Public | RF_ArchetypeObject));
				if (TestTrue(*(Label + TEXT(": mesh added under the name P takes later")), UE::SceneGraphAPI::AddComponent(&Entity, Added) && Added->GetFName() == AddedName))
				{
					SetInt64("TranslucencySortPriority", FComboValues::EditSort(Level), *Added);
					// The added mesh's Tan slot replaced as the picker does it, so that a slot wrapper of its own is observable
					const FObjectProperty* TanSlot = CastFieldChecked<FObjectProperty>(FindByVerseName(Added->GetClass(), "Tan"));
					UObject* NewWrapper = MakeSlotWrapper(EComboEdit::SlotReplace, *Added, Content);
					EditLikeDetailsPanel({ TanSlot }, [&]() { TanSlot->SetObjectPropertyValue_InContainer(Added, NewWrapper); }, *Added);
					SetDouble("Roughness", FComboValues::EditRoughness(Level), *NewWrapper);
				}
				break;
			}
			case EComboEdit::ChildAdd:
				UE::SceneGraphAPI::CreateEntity(&Entity, verse::entity::StaticClass(), FName(TEXT("OwnChild")));
				break;
			case EComboEdit::ChildRemove:
				if (Case.bPostSave && Level == EComboLevel::Instance)
				{
					// Removed after the first save, which saves the children's externalization only
					break;
				}
				if (verse::entity* Child = FindChildByPrefix(Entity, *TemplateChild.ToString()))
				{
					TestTrue(*(Label + TEXT(": template child removed")), UE::SceneGraphAPI::RemoveOwnedEntity(&Entity, Child));
				}
				else
				{
					AddError(Label + TEXT(": no template child to remove"));
				}
				break;
			case EComboEdit::Transform:
				SetLocalTranslation(FComboValues::EditTranslation(Level), *FindComponent<verse::transform_component>(Entity));
				break;
			case EComboEdit::ComponentsOverriddenWhole:
			{
				// The whole array overridden, as FOverridableManager::OverrideProperty records a container property: a Replace node
				const FProperty* ComponentsProperty = verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetComponentsPropertyFName());
				if (TestNotNull(*(Label + TEXT(": the entity's Components property")), ComponentsProperty))
				{
					FOverridableManager::Get().OverrideProperty(&Entity, FPropertyVisitorPath{ FPropertyVisitorInfo(ComponentsProperty) });
					const FOverriddenPropertySet* Overrides = FOverridableManager::Get().GetOverriddenProperties(&Entity);
					const FOverriddenPropertyNode* ArrayNode = Overrides != nullptr ? Overrides->GetOverriddenPropertyNode(FOverriddenPropertyNodeID(ComponentsProperty)) : nullptr;
					TestTrue(*(Label + TEXT(": the Components array is recorded as replaced")), ArrayNode != nullptr && ArrayNode->GetOperation() == EOverriddenPropertyOperation::Replace);
				}
				break;
			}
			case EComboEdit::ChildOverride:
				// A child added under the inherited template child: the template child is overridden at this level, which saves an export of it
				if (verse::entity* Child = FindChildByPrefix(Entity, *TemplateChild.ToString()))
				{
					UE::SceneGraphAPI::CreateEntity(Child, verse::entity::StaticClass(), FName(ComboOverrideGrandChildName()));
				}
				else
				{
					AddError(Label + TEXT(": no template child to override"));
				}
				break;
			}
		}
	};

	// The prefab levels, each built from its sharing key alone (FComboPKey, FComboQKey: BuildP and BuildQ take nothing else of a case), so the
	// cases whose keys are equal share the prefab. P derives the base prefab, makes room for the components a derived level adds, takes its
	// edits and is saved, which compiles it (UEntityPrefab::PreSaveRoot); Q is made from a root holding an instance of P (the root becomes an
	// instance of Q in the map, the subject of no case), its nested child takes Q's edits, and Q is saved with the map
	auto BuildP = [&](const FComboPKey& Key, const FString& AssetName) -> UEntityPrefab*
	{
		UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(BasePrefab->GeneratedClass), *AssetName, Folder / AssetName);
		if (Prefab == nullptr)
		{
			return nullptr;
		}
		if (Key.bRemoveRotateSelf)
		{
			UE::SceneGraphAPI::RemoveComponent(PrefabRootOf(Prefab), FindComponentByName(*PrefabRootOf(Prefab), RotateSelfName));
		}
		if (Key.bNameTakenLater)
		{
			UE::SceneGraphAPI::RemoveComponent(PrefabRootOf(Prefab), FindComponent<verse::mesh_component>(*PrefabRootOf(Prefab)));
		}
		ApplyEdits(Key.ToEditCase(), EComboLevel::Prefab, *PrefabRootOf(Prefab));
		// Compiled, with its garbage collection, before the save, which saves the packages of P's externally saved entities that exist by
		// then (SavePrefab): without the compile the save's own compile makes them during the save and the editor process ends; without
		// the garbage collection the packages the compile replaced are still listed and the save crashes on one (ChildRemove, externalized
		// at P)
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
		TestTrue(*FString::Printf(TEXT("%s (%s): P saved"), *AssetName, *Key.ToString()), SavePrefab(*Prefab));
		return Prefab;
	};
	auto BuildQ = [&](const FComboQKey& Key, const UEntityPrefab& PrefabP, const FString& AssetName) -> UEntityPrefab*
	{
		UWorld* EditorWorld = GEditor->GetEditorWorldContext().World();
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(EditorWorld->PersistentLevel)->GetLevelEntity();
		verse::entity* Root = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot).SetEntityName(*(AssetName + TEXT("_Source"))));
		UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(Root, TSubclassOf<verse::entity>(PrefabP.GeneratedClass)).SetEntityName("Nested"));
		UEntityPrefab* Prefab = UE::SceneGraphUtil::CreateEmptyPrefab(*AssetName, Folder / AssetName);
		verse::entity* Instance = Prefab != nullptr ? UE::SceneGraphUtil::CreatePrefabFromEntity(Root, Prefab) : nullptr;
		if (!TestNotNull(*FString::Printf(TEXT("%s (%s): the source root became an instance"), *AssetName, *Key.ToString()), Instance) || !TestNotNull(*FString::Printf(TEXT("%s (%s): Q's nested child"), *AssetName, *Key.ToString()), NestedChildOf(*PrefabRootOf(Prefab))))
		{
			return nullptr;
		}
		// Q's edits are made in the prefab (its nested child), as in the prefab editor: CreatePrefabFromEntity does not keep the children
		// externalization of the converted hierarchy, so an edit made before the conversion could not test the externalized layout. The
		// compile skips its garbage collection: Q is saved with the map by SaveOwnedDirtyPackages, which collects garbage first
		if (!Key.Edits.IsEmpty())
		{
			ApplyEdits(Key.ToEditCase(), EComboLevel::NestingPrefab, *NestedChildOf(*PrefabRootOf(Prefab)));
			FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave | EBlueprintCompileOptions::SkipGarbageCollection);
		}
		return Prefab;
	};
	// A prefab level as the live prefab shows it, the fingerprint every case sharing the prefab must find unchanged while the cases are built
	auto LiveFingerprint = [&](const UEntityPrefab& Prefab, bool bNestedChild)
	{
		const verse::entity* Level = bNestedChild ? NestedChildOf(*PrefabRootOf(&Prefab)) : PrefabRootOf(&Prefab);
		return Level != nullptr ? ObserveRendered(*Level, TemplateChildBase).ToString(/*bWithNames*/ true) : FString(TEXT("(no level)"));
	};

	// Build every case: its P and Q (shared by key), and its map instance (of P, or of Q)
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	const FString MapPath = Folder / FString::Printf(TEXT("EMC_Map_%s"), *RunId);
	TestTrue(TEXT("Map saved (first)"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	TMap<FString, UEntityPrefab*> PByKey;
	TMap<FString, UEntityPrefab*> QByKey;
	TMap<const UEntityPrefab*, FString> BuiltFingerprints;
	TArray<FComboRun> Runs;
	int32 Index = 0;
	for (const FComboCase& Case : Cases)
	{
		// The undo buffer emptied per case: the build's transactions otherwise pile up in it and slow each later case down (nothing in the
		// test undoes an edit)
		GEditor->ResetTransaction(FText::FromString(TEXT("ComboMatrix build")));
		FComboRun& Run = Runs.AddDefaulted_GetRef();
		Run.Case = Case;
		++Index;
		const FComboPKey PKey = FComboPKey::Of(Case);
		if (UEntityPrefab* const* SharedP = PByKey.Find(PKey.ToString()))
		{
			Run.P = *SharedP;
		}
		else
		{
			Run.P = BuildP(PKey, FString::Printf(TEXT("EMC_P_%d_%s"), PByKey.Num(), *RunId));
			if (Run.P != nullptr)
			{
				PByKey.Add(PKey.ToString(), Run.P);
			}
		}
		if (!TestNotNull(*(Case.Name() + TEXT(": P created")), Run.P))
		{
			Runs.Pop();
			continue;
		}
		CheckSharedPrefab(*Run.P, TEXT("P level while the cases are built"), LiveFingerprint(*Run.P, /*bNestedChild*/ false), BuiltFingerprints, Run);

		World = GEditor->GetEditorWorldContext().World();
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
		const FString EntityName = FString::Printf(TEXT("EMC_%d"), Index - 1);
		if (Case.Chain == EComboChain::Flat)
		{
			verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Run.P->GeneratedClass)).SetEntityName(*EntityName));
			if (!TestNotNull(*(Case.Name() + TEXT(": P instance")), Instance))
			{
				Runs.Pop();
				continue;
			}
			Run.InstanceName = Instance->GetFName();
		}
		else
		{
			const FComboQKey QKey = FComboQKey::Of(Case);
			if (UEntityPrefab* const* SharedQ = QByKey.Find(QKey.ToString()))
			{
				Run.Q = *SharedQ;
			}
			else
			{
				Run.Q = BuildQ(QKey, *Run.P, FString::Printf(TEXT("EMC_Q_%d_%s"), QByKey.Num(), *RunId));
				if (Run.Q != nullptr)
				{
					QByKey.Add(QKey.ToString(), Run.Q);
				}
			}
			if (!TestNotNull(*(Case.Name() + TEXT(": Q created")), Run.Q))
			{
				Runs.Pop();
				continue;
			}
			CheckSharedPrefab(*Run.Q, TEXT("Q level (nested child) while the cases are built"), LiveFingerprint(*Run.Q, /*bNestedChild*/ true), BuiltFingerprints, Run);
			World = GEditor->GetEditorWorldContext().World();
			LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Run.Q->GeneratedClass)).SetEntityName(*EntityName));
			if (!TestNotNull(*(Case.Name() + TEXT(": Q instance")), Instance))
			{
				Runs.Pop();
				continue;
			}
			Run.InstanceName = Instance->GetFName();
		}
		World = GEditor->GetEditorWorldContext().World();
		if (Case.HasEditAt(EComboLevel::Instance))
		{
			verse::entity* Subject = ComboSubject(World, Run);
			if (!TestNotNull(*(Case.Name() + TEXT(": subject")), Subject))
			{
				Runs.Pop();
				continue;
			}
			ApplyEdits(Case, EComboLevel::Instance, *Subject);
		}
	}
	GEditor->ResetTransaction(FText::FromString(TEXT("ComboMatrix build")));
	UE_LOGF(LogTemp, Display, "[ComboMatrix] %ls: %d cases built from %d P and %d Q (the cases with equal sharing keys share a prefab)", *InParameters, Runs.Num(), PByKey.Num(), QByKey.Num());
	TestTrue(TEXT("Map and prefabs saved"), UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));

	// The removals made after the first save: only the dirty packages are saved again, which must not include the removal's owner
	{
		World = GEditor->GetEditorWorldContext().World();
		TArray<TPair<int32, FString>> OwnerFiles;
		for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
		{
			FComboRun& Run = Runs[RunIndex];
			if (!Run.Case.bPostSave)
			{
				continue;
			}
			verse::entity* Subject = ComboSubject(World, Run);
			verse::entity* Child = Subject != nullptr ? FindChildByPrefix(*Subject, *TemplateChild.ToString()) : nullptr;
			if (!TestNotNull(*(Run.Case.Name() + TEXT(": template child to remove after the save")), Child) || !TestTrue(*(Run.Case.Name() + TEXT(": children externalized before the removal")), Subject->GetSaveOwnedEntitiesAsExternalFiles()))
			{
				continue;
			}
			TestTrue(*(Run.Case.Name() + TEXT(": template child removed after the save")), UE::SceneGraphAPI::RemoveOwnedEntity(Subject, Child));
			const FString OwnerFile = FPackageName::LongPackageNameToFilename(Subject->GetPackage()->GetName(), Subject->GetPackage()->ContainsMap() ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension());
			OwnerFiles.Add({ RunIndex, OwnerFile });
			TestFalse(*FString::Printf(TEXT("%s: the removal does not dirty its owner's package '%s'"), *Run.Case.Name(), *Subject->GetPackage()->GetName()), Subject->GetPackage()->IsDirty());
		}
		if (!OwnerFiles.IsEmpty())
		{
			TArray<FDateTime> Before;
			for (const TPair<int32, FString>& Owner : OwnerFiles)
			{
				Before.Add(IFileManager::Get().GetTimeStamp(*Owner.Value));
			}
			TestTrue(TEXT("Removals saved"), UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
			for (int32 OwnerIndex = 0; OwnerIndex < OwnerFiles.Num(); ++OwnerIndex)
			{
				const FString& Name = Runs[OwnerFiles[OwnerIndex].Key].Case.Name();
				TestEqual(*FString::Printf(TEXT("%s: the owner's package '%s' was not saved again"), *Name, *OwnerFiles[OwnerIndex].Value), IFileManager::Get().GetTimeStamp(*OwnerFiles[OwnerIndex].Value), Before[OwnerIndex]);
			}
		}
	}
	// Each prefab once: cases with equal sharing keys share their prefabs
	TSet<const UEntityPrefab*> InvalidatedPrefabs;
	for (const FComboRun& Run : Runs)
	{
		for (const UEntityPrefab* Prefab : { Run.P, Run.Q })
		{
			bool bAlreadyInvalidated = false;
			InvalidatedPrefabs.Add(Prefab, &bAlreadyInvalidated);
			if (Prefab != nullptr && !bAlreadyInvalidated)
			{
				ClassMetaData->InvalidatePackage(Prefab->GetPackage()->GetFName());
			}
		}
	}
	World = GEditor->GetEditorWorldContext().World();
	const double BuildTime = FPlatformTime::Seconds();

	// Before P's later edit: the subjects' paths, the externalized layout, and each prefab level from its class metadata (the same for every
	// case sharing the prefab)
	TMap<const UEntityPrefab*, FString> SavedFingerprints;
	for (FComboRun& Run : Runs)
	{
		const verse::entity* Subject = ComboSubject(World, Run);
		if (!TestNotNull(*(Run.Case.Name() + TEXT(": subject after the save")), Subject))
		{
			continue;
		}
		Run.SubjectPath = FSoftObjectPath(Subject).ToString();

		if (Run.Case.bExternal)
		{
			for (const FComboEditAt& EditAt : Run.Case.Edits)
			{
				if (!IsChildEdit(EditAt.Edit))
				{
					continue;
				}
				const verse::entity* EditLevel = EditAt.Level == EComboLevel::Prefab ? PrefabRootOf(Run.P) : EditAt.Level == EComboLevel::NestingPrefab ? NestedChildOf(*PrefabRootOf(Run.Q)) : Subject;
				const FString Label = FString::Printf(TEXT("%s: children externalized at %s"), *Run.Case.Name(), ComboLevelName(EditAt.Level));
				if (!TestTrue(*Label, EditLevel->GetSaveOwnedEntitiesAsExternalFiles()))
				{
					continue;
				}
				if (EditAt.Edit == EComboEdit::ChildAdd)
				{
					const verse::entity* Own = FindChildByPrefix(*EditLevel, TEXT("OwnChild"));
					TestTrue(*(Label + TEXT(": its own child is saved in a package of its own")), Own != nullptr && Own->GetPackage() != EditLevel->GetPackage());
				}
				else if (EditAt.Edit == EComboEdit::ChildOverride)
				{
					const verse::entity* Overridden = FindChildByPrefix(*EditLevel, *TemplateChild.ToString());
					TestTrue(*(Label + TEXT(": the overridden template child is saved in a package of its own")), Overridden != nullptr && Overridden->GetPackage() != EditLevel->GetPackage());
				}
				else
				{
					const FString Placeholder = RemovePlaceholderPackageName(*EditLevel, TemplateChild);
					TestTrue(*FString::Printf(TEXT("%s: the removal placeholder '%s' was saved"), *Label, *Placeholder), FPackageName::DoesPackageExist(Placeholder));
				}
			}
		}

		FComboRendered PFromMetaData;
		if (TestTrue(*(Run.Case.Name() + TEXT(": P has class metadata")), ObserveTemplateFromMetaData(*Run.P, /*bNestedChild*/ false, *ClassMetaData, TemplateChildBase, PFromMetaData)))
		{
			CompareRendered(TEXT("P level"), PFromMetaData, ObserveRendered(*PrefabRootOf(Run.P), TemplateChildBase), Run);
			CheckSharedPrefab(*Run.P, TEXT("P level from its class metadata"), PFromMetaData.ToString(/*bWithNames*/ true), SavedFingerprints, Run);
		}
		if (Run.Q != nullptr)
		{
			FComboRendered QFromMetaData;
			if (TestTrue(*(Run.Case.Name() + TEXT(": Q's nested child has class metadata")), ObserveTemplateFromMetaData(*Run.Q, /*bNestedChild*/ true, *ClassMetaData, TemplateChildBase, QFromMetaData)))
			{
				CompareRendered(TEXT("Q level (nested child)"), QFromMetaData, ObserveRendered(*NestedChildOf(*PrefabRootOf(Run.Q)), TemplateChildBase), Run);
				CheckSharedPrefab(*Run.Q, TEXT("Q level (nested child) from its class metadata"), QFromMetaData.ToString(/*bWithNames*/ true), SavedFingerprints, Run);
			}
		}
	}

	// A later removal of the template child at P or Q (FComboCase::bLateRemoveChild), at the prefab's root or at Q's nested child: externalized
	// first when the case says so, in which case the removal is a removal placeholder
	auto RemoveTemplateChildLater = [&](const FString& Label, bool bExternal, verse::entity& RemovingLevel)
	{
		if (bExternal)
		{
			UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(&RemovingLevel, true);
		}
		if (verse::entity* Child = FindChildByPrefix(RemovingLevel, *TemplateChild.ToString()))
		{
			TestTrue(*Label, UE::SceneGraphAPI::RemoveOwnedEntity(&RemovingLevel, Child));
		}
		else
		{
			AddError(Label + TEXT(": no template child to remove"));
		}
	};

	// P's later edit, made once per P from its key alone (EditPLater takes nothing else of a case); only P is saved again
	auto EditPLater = [&](const FComboPKey& Key, UEntityPrefab& Prefab)
	{
		const FString Label = FString::Printf(TEXT("%s (%s)"), *Prefab.GetName(), *Key.ToString());
		verse::entity* PRoot = PrefabRootOf(&Prefab);
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*PRoot);
		if (Key.bLateRemoveMesh)
		{
			if (Mesh != nullptr && Mesh->GetClass() == MeshClass)
			{
				TestTrue(*(Label + TEXT(": P's mesh removed later")), UE::SceneGraphAPI::RemoveComponent(PRoot, Mesh));
			}
		}
		else if (Key.bLateReclassMesh)
		{
			// P's own mesh replaced under its name by one of the template's mesh class (P owns it, so its compile keeps the replacement)
			if (Mesh != nullptr && Mesh->GetClass() != MeshClass)
			{
				const FName MeshName = Mesh->GetFName();
				TestTrue(*(Label + TEXT(": P's own mesh destroyed later")), UE::SceneGraphAPI::DestroyComponent(PRoot, Mesh));
				verse::component* Reclassed = NewObject<verse::component>(PRoot, MeshClass, MeshName, RF_Transactional | PRoot->GetMaskedFlags(RF_Public | RF_ArchetypeObject));
				TestTrue(*(Label + TEXT(": P's mesh of the template's class added later under its name")), UE::SceneGraphAPI::AddComponent(PRoot, Reclassed) && Reclassed->GetFName() == MeshName);
			}
		}
		else if (Mesh != nullptr && Mesh->GetClass() == MeshClass)
		{
			SetInt64("TranslucencySortPriority", FComboValues::LateSort, *Mesh);
			UObject& Tan = *SlotWrapper(*Mesh, "Tan");
			if (FindByVerseName(Tan.GetClass(), "MyColorParam") != nullptr)
			{
				SetStructMember("MyColorParam", "R", FComboValues::LateR, Tan);
			}
			else if (FindByVerseName(Tan.GetClass(), "Roughness") != nullptr)
			{
				SetDouble("Roughness", FComboValues::LateRoughness, Tan);
			}
		}
		if (Key.bNameTakenLater && Key.bLateNameTakenByMesh)
		{
			// P takes the name a derived level added a component under, with a mesh of the other mesh class (P has no mesh then) and a sort of
			// its own
			const FName TakenName = Key.bLateMeshOtherName ? ComboLaterMeshName() : ComboTakenLaterName();
			verse::mesh_component* Taken = NewObject<verse::mesh_component>(PRoot, OtherMeshClass, TakenName, RF_Transactional | PRoot->GetMaskedFlags(RF_Public | RF_ArchetypeObject));
			if (TestTrue(*(Label + TEXT(": P's mesh of the other class added later")), UE::SceneGraphAPI::AddComponent(PRoot, Taken) && Taken->GetFName() == TakenName))
			{
				SetInt64("TranslucencySortPriority", FComboValues::LateSort, *Taken);
			}
		}
		else if (Key.bNameTakenLater)
		{
			// P takes back the name a derived level added a component under
			verse::component* RotateSelf = UE::SceneGraphAPI::CreateComponent(PRoot, TSubclassOf<verse::component>(RotateSelfClass));
			TestTrue(*(Label + TEXT(": P's rotate_self added later under its former name")), RotateSelf != nullptr && RotateSelf->GetFName() == RotateSelfName);
		}
		SetLocalTranslation(FComboValues::LateTranslation(), *FindComponent<verse::transform_component>(*PRoot));
		UE::SceneGraphAPI::CreateEntity(PRoot, verse::entity::StaticClass(), FName(TEXT("LateChild")));
		if (Key.bLateRemoveChild)
		{
			RemoveTemplateChildLater(Label + TEXT(": template child removed later at P"), Key.bLateRemoveChildExternal, *PRoot);
		}
		else if (verse::entity* Template = FindChildByPrefix(*PRoot, *TemplateChild.ToString()))
		{
			UE::SceneGraphAPI::CreateEntity(Template, verse::entity::StaticClass(), FName(TEXT("LateGrandChild")));
		}
		// Compiled with its garbage collection before the save, as P is when it is built
		FKismetEditorUtilities::CompileBlueprint(&Prefab, EBlueprintCompileOptions::SkipSave);
		TestTrue(*(Label + TEXT(": P re-saved")), SavePrefab(Prefab));
	};
	TSet<const UEntityPrefab*> LateEdited;
	TMap<const UEntityPrefab*, FString> LateFingerprints;
	for (FComboRun& Run : Runs)
	{
		if (!Run.Case.bLate)
		{
			continue;
		}
		const FComboPKey PKey = FComboPKey::Of(Run.Case);
		bool bAlreadyEdited = false;
		LateEdited.Add(Run.P, &bAlreadyEdited);
		if (!bAlreadyEdited)
		{
			EditPLater(PKey, *Run.P);
		}
		if (PKey.bLateRemoveChild && PKey.bLateRemoveChildExternal)
		{
			const FString Placeholder = RemovePlaceholderPackageName(*PrefabRootOf(Run.P), TemplateChild);
			TestTrue(*FString::Printf(TEXT("%s: P's removal placeholder '%s' was saved"), *Run.Case.Name(), *Placeholder), FPackageName::DoesPackageExist(Placeholder));
		}

		FComboRendered NewPFromMetaData;
		if (TestTrue(*(Run.Case.Name() + TEXT(": new P has class metadata")), ObserveTemplateFromMetaData(*Run.P, /*bNestedChild*/ false, *ClassMetaData, TemplateChildBase, NewPFromMetaData)))
		{
			CompareRendered(TEXT("new P level"), NewPFromMetaData, ObserveRendered(*PrefabRootOf(Run.P), TemplateChildBase), Run);
			CheckSharedPrefab(*Run.P, TEXT("new P level from its class metadata"), NewPFromMetaData.ToString(/*bWithNames*/ true), LateFingerprints, Run);
		}
	}

	// Q's later removal of its nested child's template child, made once per Q from its key alone; only Q is saved again
	for (FComboRun& Run : Runs)
	{
		const FComboQKey QKey = FComboQKey::Of(Run.Case);
		if (!QKey.bLateRemoveChild || Run.Q == nullptr)
		{
			continue;
		}
		verse::entity* QNested = NestedChildOf(*PrefabRootOf(Run.Q));
		if (!TestNotNull(*(Run.Case.Name() + TEXT(": Q's nested child for the later removal")), QNested))
		{
			continue;
		}
		bool bAlreadyEdited = false;
		LateEdited.Add(Run.Q, &bAlreadyEdited);
		if (!bAlreadyEdited)
		{
			const FString Label = FString::Printf(TEXT("%s (%s)"), *Run.Q->GetName(), *QKey.ToString());
			RemoveTemplateChildLater(Label + TEXT(": template child removed later at Q"), QKey.bLateRemoveChildExternal, *QNested);
			// Compiled with its garbage collection before the save, as P is: SavePrefab lists the dirty packages below the prefab, and a
			// package the compile replaced, not collected yet, fails the save (externalized removal at Q)
			FKismetEditorUtilities::CompileBlueprint(Run.Q, EBlueprintCompileOptions::SkipSave);
			TestTrue(*(Label + TEXT(": Q re-saved")), SavePrefab(*Run.Q));
		}
		if (QKey.bLateRemoveChildExternal)
		{
			const FString Placeholder = RemovePlaceholderPackageName(*NestedChildOf(*PrefabRootOf(Run.Q)), TemplateChild);
			TestTrue(*FString::Printf(TEXT("%s: Q's removal placeholder '%s' was saved"), *Run.Case.Name(), *Placeholder), FPackageName::DoesPackageExist(Placeholder));
		}
		FComboRendered NewQFromMetaData;
		if (TestTrue(*(Run.Case.Name() + TEXT(": new Q's nested child has class metadata")), ObserveTemplateFromMetaData(*Run.Q, /*bNestedChild*/ true, *ClassMetaData, TemplateChildBase, NewQFromMetaData)))
		{
			CompareRendered(TEXT("new Q level (nested child)"), NewQFromMetaData, ObserveRendered(*NestedChildOf(*PrefabRootOf(Run.Q)), TemplateChildBase), Run);
			CheckSharedPrefab(*Run.Q, TEXT("new Q level (nested child) from its class metadata"), NewQFromMetaData.ToString(/*bWithNames*/ true), LateFingerprints, Run);
		}
	}

	// The map's metadata, read without loading the map
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
	TestTrue(TEXT("The map is not loaded while its metadata is read"), FindPackage(nullptr, *MapPath) == nullptr);
	{
		FScanOptions Options;
		Options.ClassProvider = ClassMetaData;
		FEntityMetaDataStore Store;
		FScanResult ScanResult;
		TestTrue(TEXT("The map's metadata was read"), ScanPackageMetaData(MapFilename, FName(*MapPath), Options, Store, &ScanResult));
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		// Every removal placeholder of the map and of the prefab levels: the archetype path the metadata matches it with is its saved tag
		const int32 NumPlaceholders = UE::EntityMetaData::Tests::Utils::CheckRemovalPlaceholderArchetypePaths(*this, Store, ClassMetaData, InParameters);
		UE_LOGF(LogTemp, Display, "[ComboMatrix] %ls: %d removal placeholders, each matched by the archetype path the metadata computes", *InParameters, NumPlaceholders);
		const FEntityMetaDataStore& ReadStore = Store;

		TMap<FString, int32> RunBySubjectPath;
		for (int32 RunIndex = 0; RunIndex < Runs.Num(); ++RunIndex)
		{
			RunBySubjectPath.Add(Runs[RunIndex].SubjectPath, RunIndex);
		}
		const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(ReadStore, ClassMetaData);
		Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
		{
			if (const int32* RunIndex = RunBySubjectPath.Find(Tree->GetPath(Entity).ToString()))
			{
				FComboRun& Run = Runs[*RunIndex];
				Run.FromMetaData = ObserveComboFromMetaData(*Tree, Entity, TemplateChildBase);
				Run.bFoundInMetaData = true;
				if (Tree->HasStoreEntity(Entity))
				{
					Run.bHasOwnRecord = true;
					Run.bRecordHasExternalChildren = ReadStore.GetRecord(Tree->GetStoreEntityId(Entity)).bHasExternalChildren;
				}
			}
		});
	}
	const double ReadTime = FPlatformTime::Seconds();

	World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename);
	if (!TestNotNull(TEXT("Map reloaded"), World))
	{
		return false;
	}

	int32 NumLoadingFailed = 0;
	int32 NumMetaDataFailed = 0;
	int32 NumExternalGates = 0;
	int32 NumNotListedByRegistry = 0;
	for (FComboRun& Run : Runs)
	{
		const FString Name = Run.Case.Name();
		const verse::entity* Loaded = ComboSubject(World, Run);
		if (!TestNotNull(*(Name + TEXT(": subject reloaded")), Loaded))
		{
			++NumLoadingFailed;
			continue;
		}

		// Loading against the override semantics
		FComboObserved Observed = ObserveCombo(*Loaded, MeshClass, TemplateChild);
		FComboObserved Expected = ExpectCombo(Run.Case, BaseObserved, Content);
		if (Expected.MeshName.IsNone())
		{
			// A name the editor picked is not part of the oracle; the metadata comparison below still checks it
			Observed.MeshName = NAME_None;
		}
		const bool bLoadingMatches = Observed.ToString() == Expected.ToString();
		TestEqual(*(Name + TEXT(": Loading: matches the override semantics")), Observed.ToString(), Expected.ToString());
		NumLoadingFailed += bLoadingMatches ? 0 : 1;

		// Metadata, read without loading, against loading
		const FComboRendered Live = ObserveRendered(*Loaded, TemplateChildBase);
		if (Run.bFoundInMetaData)
		{
			CompareRendered(TEXT("metadata vs loading"), Run.FromMetaData, Live, Run, /*bWithNames*/ true);
		}
		else
		{
			Run.MetaDataMismatches.Add(FString::Printf(TEXT("subject '%s' not found in the map's metadata"), *Run.SubjectPath));
		}

		// Where the subject's children are saved: the record's flag against loading's gate
		const bool bLoadedExternalized = HasLoadedExternalizedChildren(*Loaded);
		NumExternalGates += bLoadedExternalized ? 1 : 0;
		if (Run.bHasOwnRecord && Run.bRecordHasExternalChildren != bLoadedExternalized)
		{
			Run.MetaDataMismatches.Add(FString::Printf(TEXT("the record's external-children flag is %d, loading's Externalized operation on OwnedEntities %s"), Run.bRecordHasExternalChildren ? 1 : 0, bLoadedExternalized ? TEXT("present") : TEXT("absent")));
		}
		if (bLoadedExternalized)
		{
			// Pinned: the children an externalized parent inherits from P's later edit (P being a level the parent inherits from) have no
			// package of their own until the parent is saved again (packages are created on load without dirtying), so the asset registry
			// alone misses exactly those. The metadata lists children from the records of the levels the parent inherits from, so the
			// metadata has to list them all the same.
			const TArray<FName> NotListed = ChildrenNotListedByRegistry(*Loaded);
			NumNotListedByRegistry += NotListed.Num();
			TArray<FName> LateChildren;
			for (TNonNullPtr<verse::entity> Child : Loaded->GetEntities())
			{
				if (BaseNameOf(Child->GetFName()).ToString().StartsWith(TEXT("LateChild")))
				{
					LateChildren.Add(BaseNameOf(Child->GetFName()));
				}
			}
			TestEqual(*(Name + TEXT(": Loading: the children the asset registry alone misses are exactly those P added later")), FComboRendered::JoinNames(NotListed), FComboRendered::JoinNames(LateChildren));
			for (FName Missed : NotListed)
			{
				if (Run.bFoundInMetaData && !Run.FromMetaData.Children.Contains(Missed))
				{
					Run.MetaDataMismatches.Add(FString::Printf(TEXT("child '%s', which the asset registry alone does not list, is missing from the metadata's children"), *Missed.ToString()));
				}
			}
		}

		if (!Run.MetaDataMismatches.IsEmpty())
		{
			++NumMetaDataFailed;
			for (const FString& Mismatch : Run.MetaDataMismatches)
			{
				AddError(FString::Printf(TEXT("%s: %s"), *Name, *Mismatch));
			}
		}
		UE_LOGF(LogTemp, Display, "[ComboMatrix] %ls %ls: loaded %ls | expected %ls | live %ls%ls", Run.MetaDataMismatches.IsEmpty() ? TEXT("ok") : TEXT("FAIL"), *Name, *Observed.ToString(), *Expected.ToString(), *Live.ToString(/*bWithNames*/ true), Run.MetaDataMismatches.IsEmpty() ? TEXT("") : *(TEXT("\n  ") + FString::Join(Run.MetaDataMismatches, TEXT("\n  "))));
	}
	const double EndTime = FPlatformTime::Seconds();
	UE_LOGF(LogTemp, Display, "[ComboMatrix] %ls: %d cases; loading differs from the oracle in %d; metadata differs in %d; %.1f s (build %.1f, level checks, later edits and read %.1f, load and compare %.1f)", *InParameters, Runs.Num(), NumLoadingFailed, NumMetaDataFailed, EndTime - StartTime, BuildTime - StartTime, ReadTime - BuildTime, EndTime - ReadTime);
	UE_LOGF(LogTemp, Display, "[ComboMatrix] %ls: %d subjects loaded with externalized children (gate checked against their records); %d children not listed by the asset registry alone, all listed by the metadata", *InParameters, NumExternalGates, NumNotListedByRegistry);
	return true;
}

/*
 * Incremental compose: after an update (a saved package, a saved or deleted prefab, a deleted package) the world metadata composes only
 * the entities the update marked dirty for composing, and the result is the one a fresh scan of the saved map composed whole gives, field
 * by field: every record's issues and composed record, and what the readers give for every resolved entity, template-only ones included
 * (Tests::DescribeComposedStore; children compared as sets, their order following when the store met them). Each case also checks how
 * many entities the update composed.
 */
namespace UE::EntityMetaData::Tests::IncrementalCompose
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using namespace UE::EntityMetaData;

static verse::entity* RootOfLevel(UWorld* InWorld)
{
	return ALevelEntity::GetOrCreateLevelEntityActor(InWorld->PersistentLevel)->GetLevelEntity();
}

static verse::entity* FindNamedChild(const verse::entity& InParent, FName InName)
{
	for (TNonNullPtr<verse::entity> Child : InParent.GetEntities())
	{
		if (Child->GetFName() == InName)
		{
			return Child.Get();
		}
	}
	return nullptr;
}

/** The work counters of composing, between two points. */
struct FComposeWork
{
	int64 NumBatches = 0;
	int64 NumDirty = 0;
	int64 NumComposed = 0;
	int64 NumCalls = 0;

	static FComposeWork Now()
	{
		const Tests::Hooks::FWorkCounts& Counters = Tests::Hooks::GetWorkCounts();
		return FComposeWork
		{
			.NumBatches = Counters.NumComposeBatches,
			.NumDirty = Counters.NumComposeDirty,
			.NumComposed = Counters.NumComposed,
			.NumCalls = Counters.NumComposeCalls,
		};
	}

	FComposeWork Since(const FComposeWork& InBefore) const
	{
		return FComposeWork
		{
			.NumBatches = NumBatches - InBefore.NumBatches,
			.NumDirty = NumDirty - InBefore.NumDirty,
			.NumComposed = NumComposed - InBefore.NumComposed,
			.NumCalls = NumCalls - InBefore.NumCalls,
		};
	}

	FString ToString() const
	{
		return FString::Printf(TEXT("%lld composes, %lld entities dirty, %lld composed, %lld compose calls"), NumBatches, NumDirty, NumComposed, NumCalls);
	}
};

/**
 * Description lines with each entity's children sorted: their order follows when a store met them, which differs between an applied save and a scan.
 */
static void SortChildrenInDescription(TMap<FString, FString>& InOutLines)
{
	for (TPair<FString, FString>& Line : InOutLines)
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

/**
 * The world metadata's store, composed incrementally since it was read, against a fresh scan of the open map's saved packages composed
 * whole: no difference. Every case saves what it changed, so the files hold what the world store applied.
 */
static void CheckEqualsFullCompose(FAutomationTestBase& InTest, const TCHAR* InWhat, UEntityWorldMetaData& InWorldMetaData)
{
	InTest.TestEqual(*FString::Printf(TEXT("%s: nothing is left dirty for composing"), InWhat), InWorldMetaData.GetStore().NumComposeDirty(), 0);
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	const UWorld* World = GEditor->GetEditorWorldContext().World();
	const FString MapPath = World->GetOutermost()->GetName();
	FEntityMetaDataStore Fresh;
	FScanOptions Options;
	Options.ClassProvider = ClassMetaData;
	ScanPackageMetaData(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()), FName(*MapPath), Options, Fresh);
	Compose::ComposeDirtyEntities(ClassMetaData, Fresh);
	TMap<FString, FString> Incremental;
	Tests::DescribeComposedStore(InWorldMetaData.GetStore(), ClassMetaData, Incremental);
	TMap<FString, FString> Full;
	Tests::DescribeComposedStore(Fresh, ClassMetaData, Full);
	SortChildrenInDescription(Incremental);
	SortChildrenInDescription(Full);
	TArray<FString> Diffs;
	Tests::DiffComposedStoreDescriptions(Incremental, Full, Diffs);
	for (int32 Index = 0; Index < FMath::Min(Diffs.Num(), 10); ++Index)
	{
		InTest.AddError(FString::Printf(TEXT("%s: differs from a fresh scan composed whole: %s"), InWhat, *Diffs[Index]));
	}
	InTest.AddInfo(FString::Printf(TEXT("%s: %d lines compared with a fresh scan composed whole, %d differ."), InWhat, Full.Num(), Diffs.Num()));
	InTest.TestTrue(*FString::Printf(TEXT("%s: something was compared"), InWhat), Full.Num() > 0 || InWorldMetaData.GetStore().Num() == 0);
	InTest.TestEqual(*FString::Printf(TEXT("%s: the incremental compose equals a fresh scan composed whole"), InWhat), Diffs.Num(), 0);
}

/** The entities of the store at InPath and below it. */
static int32 CountSubtree(const FEntityMetaDataStore& InStore, const FSoftObjectPath& InPath)
{
	int32 Count = 0;
	InStore.ForEachInSubtree(InStore.FindEntity(InPath), [&Count](FEntityMetaDataId)
	{
		++Count;
	});
	return Count;
}

/** Adds the paths of the entities of the store at InPath and below it to OutPaths. */
static void AddSubtreePaths(const FEntityMetaDataStore& InStore, const FSoftObjectPath& InPath, TSet<FSoftObjectPath>& OutPaths)
{
	InStore.ForEachInSubtree(InStore.FindEntity(InPath), [&InStore, &OutPaths](FEntityMetaDataId Id)
	{
		OutPaths.Add(InStore.GetEntityPath(Id));
	});
}

/**
 * Which entities of the store a save composed (InComposed: Tests::Hooks::TakeCapturedComposedEntities' list over the save): every entity of InExpected, and
 * no other entity of the store. Entities of other stores (the class template stores a prefab's save composes again) are not this store's
 * and are left out. How many times each was composed is not checked: one save can run several composes.
 */
static void CheckComposedOnly(FAutomationTestBase& InTest, const FEntityMetaDataStore& InStore, const TArray<FSoftObjectPath>& InComposed, const TSet<FSoftObjectPath>& InExpected)
{
	TSet<FSoftObjectPath> ComposedOfStore;
	for (const FSoftObjectPath& Path : InComposed)
	{
		if (!InStore.FindEntity(Path).IsSet())
		{
			continue;
		}
		ComposedOfStore.Add(Path);
		if (!InExpected.Contains(Path))
		{
			InTest.AddError(FString::Printf(TEXT("'%s' was composed, though the save changes nothing it reads."), *Path.ToString()));
		}
	}
	for (const FSoftObjectPath& Path : InExpected)
	{
		if (!ComposedOfStore.Contains(Path))
		{
			InTest.AddError(FString::Printf(TEXT("'%s' was not composed, though the save changes what it reads."), *Path.ToString()));
		}
	}
	InTest.AddInfo(FString::Printf(TEXT("%d entities of the store composed (%d composes of any store), %d expected."), ComposedOfStore.Num(), InComposed.Num(), InExpected.Num()));
}

/** What the metadata says of the resolved entity at InPath: its issues, its mesh's sort priority and its local translation. */
static FString ReadEntity(const FEntityMetaDataStore& InStore, const FSoftObjectPath& InPath)
{
	FString Out = TEXT("not listed");
	const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(InStore, UEntityClassMetaData::Get());
	const Read::FResolvedEntityId Entity = Tree->FindByPath(InPath);
	if (Entity.IsSet())
	{
		FEntityMetaDataMeshComponentValues Visualization;
		const Read::FReadResult VisualizationResult = Read::ReadComponentValues(*Tree, Entity, Visualization);
		FEntityMetaDataTransformComponentValues Local;
		const Read::FReadResult LocalResult = Read::ReadComponentValues(*Tree, Entity, Local);
		Out = FString::Printf(TEXT("sort %s, x %s, issues %s"), VisualizationResult.HasOutput() ? *FString::Printf(TEXT("%lld"), Visualization.TranslucencySortPriority) : TEXT("-"), LocalResult.HasOutput() ? *FString::SanitizeFloat(Local.LocalTransform.GetTranslation().X) : TEXT("-"), *LexToString(Read::GetResolvedEntityIssues(*Tree, Entity)));
	}
	return Out;
}

/** The issues of the store's record at InPath. */
static EIssue RecordIssues(const FEntityMetaDataStore& InStore, const FSoftObjectPath& InPath)
{
	return InStore.GetEntityIssues(InStore.FindEntity(InPath));
}

static verse::mesh_component* AddMesh(int64 InSort, verse::entity& InOutEntity)
{
	verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(&InOutEntity, verse::mesh_component::StaticClass()));
	if (Mesh != nullptr)
	{
		SetInt64("TranslucencySortPriority", InSort, *Mesh);
	}
	return Mesh;
}

static bool MoveEntity(double InX, verse::entity& InOutEntity)
{
	verse::transform_component* Transform = UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(&InOutEntity);
	if (Transform == nullptr)
	{
		return false;
	}
	SetLocalTranslation(FVector(InX, 0.0, 0.0), *Transform);
	return true;
}

static verse::entity* TemplateOf(UEntityPrefab& InPrefab)
{
	return InPrefab.GeneratedClass != nullptr ? InPrefab.GeneratedClass->GetDefaultObject<verse::entity>() : nullptr;
}

/**
 * Compiles InPrefabs and saves their packages and InOtherPackages in one save call, on purpose: the cases that use it check what one save of
 * several packages gives (one save, one recompose). A single prefab is saved with Utils::SavePrefab.
 */
static bool CompileAndSave(TConstArrayView<UEntityPrefab*> InPrefabs, TConstArrayView<UPackage*> InOtherPackages = {})
{
	TArray<UPackage*> Packages;
	for (UEntityPrefab* Prefab : InPrefabs)
	{
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
		Packages.Add(Prefab->GetPackage());
	}
	Packages.Append(InOtherPackages.GetData(), InOtherPackages.Num());
	return UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ false);
}

/**
 * The content of the cases ("sort" is the mesh's translucency sort priority):
 * - a prefab Base, whose template has a child entity IC_Child with a mesh (sort 2) and a transform;
 * - a prefab Derived, derived from Base, which sets IC_Child's sort to 3;
 * - a map saved with one file per entity, placing three entities under its level root:
 *   - I_Base, an instance of Base that overrides IC_Child's sort (7), so I_Base's package exports IC_Child;
 *   - I_Derived, an instance of Derived that overrides nothing;
 *   - I_Plain, a plain entity (no prefab) with a mesh (sort 4) and a plain child entity P_Child with a mesh (sort 5).
 * When bPlainChildExternal, P_Child also has a plain child entity P_Grandchild with a mesh (sort 8), and I_Plain and P_Child save their
 * children in their own packages. The map is left open.
 */
struct FContent
{
	FString Folder;
	FString MapPath;
	UEntityPrefab* Base = nullptr;
	UEntityPrefab* Derived = nullptr;
	FName ChildName;
	FName BaseInstanceName;
	FName DerivedInstanceName;
	FName PlainName;
	FName PlainChildName;
	FSoftObjectPath BaseInstancePath;
	FSoftObjectPath BaseInstanceChildPath;
	FSoftObjectPath DerivedInstancePath;
	FSoftObjectPath DerivedInstanceChildPath;
	FSoftObjectPath PlainPath;
	FSoftObjectPath PlainChildPath;
	FSoftObjectPath PlainGrandchildPath;

	UWorld* World() const
	{
		return GEditor->GetEditorWorldContext().World();
	}

	verse::entity* Find(FName InName) const
	{
		return FindNamedChild(*RootOfLevel(World()), InName);
	}

	verse::entity* TemplateChild(UEntityPrefab& InPrefab) const
	{
		verse::entity* Template = TemplateOf(InPrefab);
		return Template != nullptr ? FindNamedChild(*Template, ChildName) : nullptr;
	}
};

static bool MakeContent(FAutomationTestBase& InTest, const FString& InFolder, bool bInPlainChildExternal, FContent& Out)
{
	Out.Folder = InFolder;
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8);
	Out.Base = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FString::Printf(TEXT("IC_Base_%s"), *RunId), Out.Folder / FString::Printf(TEXT("IC_Base_%s"), *RunId));
	if (!InTest.TestNotNull(TEXT("Base made"), Out.Base))
	{
		return false;
	}
	verse::entity* Child = UE::SceneGraphAPI::CreateEntity(TemplateOf(*Out.Base), verse::entity::StaticClass(), FName(TEXT("IC_Child")));
	if (!InTest.TestNotNull(TEXT("Base's child made"), Child) || !InTest.TestNotNull(TEXT("Base's child has a mesh"), AddMesh(2, *Child)) || !InTest.TestTrue(TEXT("Base's child has a transform"), MoveEntity(1.0, *Child)))
	{
		return false;
	}
	Out.ChildName = Child->GetFName();
	if (!InTest.TestTrue(TEXT("Base saved"), UE::EntityMetaData::Tests::Utils::SavePrefab(*Out.Base)))
	{
		return false;
	}
	Out.Derived = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Out.Base->GeneratedClass), *FString::Printf(TEXT("IC_Derived_%s"), *RunId), Out.Folder / FString::Printf(TEXT("IC_Derived_%s"), *RunId));
	if (!InTest.TestNotNull(TEXT("Derived made"), Out.Derived))
	{
		return false;
	}
	FKismetEditorUtilities::CompileBlueprint(Out.Derived, EBlueprintCompileOptions::SkipSave);
	verse::entity* DerivedChild = Out.TemplateChild(*Out.Derived);
	verse::mesh_component* DerivedMesh = DerivedChild != nullptr ? FindComponent<verse::mesh_component>(*DerivedChild) : nullptr;
	if (!InTest.TestNotNull(TEXT("Derived inherits the child's mesh"), DerivedMesh))
	{
		return false;
	}
	SetInt64("TranslucencySortPriority", 3, *DerivedMesh);
	if (!InTest.TestTrue(TEXT("Derived saved"), UE::EntityMetaData::Tests::Utils::SavePrefab(*Out.Derived)))
	{
		return false;
	}

	Out.MapPath = Out.Folder / FString::Printf(TEXT("IC_Map_%s"), *RunId);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	if (!InTest.TestTrue(TEXT("Empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPath)))
	{
		return false;
	}
	World = Out.World();
	verse::entity* BaseInstance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(Out.Base->GeneratedClass)).SetEntityName(TEXT("I_Base")));
	verse::entity* DerivedInstance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(Out.Derived->GeneratedClass)).SetEntityName(TEXT("I_Derived")));
	verse::entity* Plain = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), verse::entity::StaticClass()).SetEntityName(TEXT("I_Plain")));
	if (!InTest.TestTrue(TEXT("Entities placed"), BaseInstance != nullptr && DerivedInstance != nullptr && Plain != nullptr))
	{
		return false;
	}
	verse::entity* BaseInstanceChild = FindNamedChild(*BaseInstance, Out.ChildName);
	verse::mesh_component* BaseInstanceMesh = BaseInstanceChild != nullptr ? FindComponent<verse::mesh_component>(*BaseInstanceChild) : nullptr;
	if (!InTest.TestNotNull(TEXT("I_Base has the child's mesh"), BaseInstanceMesh))
	{
		return false;
	}
	SetInt64("TranslucencySortPriority", 7, *BaseInstanceMesh);
	verse::entity* PlainChild = UE::SceneGraphAPI::CreateEntity(Plain, verse::entity::StaticClass(), FName(TEXT("P_Child")));
	if (!InTest.TestTrue(TEXT("I_Plain has a mesh and a child with one"), AddMesh(4, *Plain) != nullptr && PlainChild != nullptr && AddMesh(5, *PlainChild) != nullptr))
	{
		return false;
	}
	if (bInPlainChildExternal)
	{
		verse::entity* Grandchild = UE::SceneGraphAPI::CreateEntity(PlainChild, verse::entity::StaticClass(), FName(TEXT("P_Grandchild")));
		if (!InTest.TestTrue(TEXT("P_Child has a child with a mesh"), Grandchild != nullptr && AddMesh(8, *Grandchild) != nullptr))
		{
			return false;
		}
		Out.PlainGrandchildPath = FSoftObjectPath(Grandchild);
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(Plain, true);
		UE::SceneGraphUtil::SetOwnedEntitiesAsExternalFiles(PlainChild, true);
	}
	Out.BaseInstanceName = BaseInstance->GetFName();
	Out.DerivedInstanceName = DerivedInstance->GetFName();
	Out.PlainName = Plain->GetFName();
	Out.PlainChildName = PlainChild->GetFName();
	Out.BaseInstancePath = FSoftObjectPath(BaseInstance);
	Out.BaseInstanceChildPath = FSoftObjectPath(BaseInstanceChild);
	Out.DerivedInstancePath = FSoftObjectPath(DerivedInstance);
	Out.DerivedInstanceChildPath = FSoftObjectPath(BaseInstanceChild != nullptr ? FindNamedChild(*DerivedInstance, Out.ChildName) : nullptr);
	Out.PlainPath = FSoftObjectPath(Plain);
	Out.PlainChildPath = FSoftObjectPath(PlainChild);
	if (!InTest.TestTrue(TEXT("Map saved with its entities"), UEditorLoadingAndSavingUtils::SaveMap(World, Out.MapPath)) || !InTest.TestTrue(TEXT("Its packages saved"), UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Out.Folder }, /*bSaveMapPackages*/ true)))
	{
		return false;
	}
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(Out.World());
	if (!InTest.TestNotNull(TEXT("World metadata"), WorldMetaData))
	{
		return false;
	}
	WorldMetaData->FlushPendingPackageChanges();
	WorldMetaData->Refresh();
	return InTest.TestTrue(TEXT("The store holds the placed entities"), WorldMetaData->GetStore().IsValid(WorldMetaData->GetStore().FindEntity(Out.BaseInstanceChildPath)) && WorldMetaData->GetStore().IsValid(WorldMetaData->GetStore().FindEntity(Out.PlainChildPath)));
}

/**
 * A property redirect from the mesh component's TranslucencySortPriority to a name no property has (a removed property: loading drops the
 * saved value, Parity.PropertyRedirects), registered for the scope. Unlike a plugin mount, registering it tells the metadata nothing: the
 * redirects mirrored onto the generated structs are refreshed only when the metadata syncs what composing reads. At the end of the scope the
 * redirect is removed and the mirrored redirects refreshed, so the next test, or the next check of a test that runs several, starts from the
 * editor's own redirects.
 */
struct FScopedSortRemovedRedirect
{
	TArray<FCoreRedirect> Redirects;

	FScopedSortRemovedRedirect()
	{
		const FProperty* Sort = UE::EntityMetaData::Rules::FindPropertyByVerseName(*verse::mesh_component::StaticClass(), TEXT("TranslucencySortPriority"));
		const UClass* Owner = Sort != nullptr ? Sort->GetOwnerClass() : nullptr;
		if (Owner != nullptr)
		{
			const FName PackageName = Owner->GetOutermost()->GetFName();
			Redirects.Emplace(ECoreRedirectFlags::Type_Property, FCoreRedirectObjectName(Sort->GetFName(), Owner->GetFName(), PackageName), FCoreRedirectObjectName(FName(TEXT("NoSuchPropertyForIncrementalComposeTest")), Owner->GetFName(), PackageName));
			FCoreRedirects::AddRedirectList(Redirects, TEXT("EntityMetaDataIncrementalComposeTest"));
		}
	}

	~FScopedSortRemovedRedirect()
	{
		if (!Redirects.IsEmpty())
		{
			FCoreRedirects::RemoveRedirectList(Redirects, TEXT("EntityMetaDataIncrementalComposeTest"));
		}
		Generated::RefreshMirroredPropertyRedirects();
	}
};

/** The change sets of every OnStoreChanged of InWorldMetaData while alive, appended, and how many were broadcast. */
struct FScopedStoreChanges
{
	UEntityWorldMetaData& WorldMetaData;
	FEntityMetaDataChanges Changes;
	int32 NumBroadcasts = 0;
	FDelegateHandle Handle;

	explicit FScopedStoreChanges(UEntityWorldMetaData& InWorldMetaData)
		: WorldMetaData(InWorldMetaData)
	{
		Handle = WorldMetaData.OnStoreChanged().AddLambda([this](const FEntityMetaDataStore& InStore, const FEntityMetaDataChanges& InChanges)
		{
			++NumBroadcasts;
			Changes.Append(InChanges);
		});
	}

	~FScopedStoreChanges()
	{
		WorldMetaData.OnStoreChanged().Remove(Handle);
	}

	bool ListsUpdated(const FEntityMetaDataStore& InStore, const FSoftObjectPath& InPath) const
	{
		return Changes.Updated.Contains(InStore.FindEntity(InPath));
	}
};

/** What a fresh read of the map composed whole gives for the entity at InPath, with every prefab read again from its file first. */
static FString ReadEntityFromFreshRead(const FContent& InContent, const FSoftObjectPath& InPath)
{
	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	ClassMetaData->Reset();
	FEntityMetaDataStore Fresh;
	FScanOptions Options;
	Options.ClassProvider = ClassMetaData;
	ScanPackageMetaData(FPackageName::LongPackageNameToFilename(InContent.MapPath, FPackageName::GetMapPackageExtension()), FName(*InContent.MapPath), Options, Fresh);
	Compose::ComposeDirtyEntities(ClassMetaData, Fresh);
	return ReadEntity(Fresh, InPath);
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

} // namespace UE::EntityMetaData::Tests::IncrementalCompose

/**
 * Incremental compose, the checks that read the content of MakeContent (bPlainChildExternal false), made once and read by each check in
 * turn: each check is named after what it checks (the names below), every event it adds has that name for its context, and a check that
 * stops at a failed condition ends that check only. Each check starts from the content as the checks before it left it, and the order
 * keeps what each one expects true:
 * - OneInputsRefreshPerRead first: it counts the redirect refreshes of a Refresh with every prefab dropped, on the content as made.
 * - SingleEntityPackage saves I_Plain's package with sort 6; no later check reads I_Plain's values.
 * - RedirectRegisteredThenSave, then RedirectRegisteredThenChecked: each registers the sort redirect for its own duration only. After each,
 *   the world store is read again (Refresh), so that the store and the cached prefabs are composed without the redirect, as MakeContent
 *   left them: RedirectRegisteredThenChecked finds the inputs changed only from a store composed without it.
 * - MidBatchRead reads a store of its own, moves IC_Child in Base's template to x 4 and saves Base. IC_Child is then moved back to x 1 and
 *   Base saved, as PrefabAndInstances first reads it at x 1.
 * - PrefabAndInstances (x 5), then BaseDerivedAndInstanceInOneSave, which sets every value it reads afterwards (x 6, sorts 13 and 17).
 * - LevelInstance opens another map, LI_Main, which places the content's map as a level instance: late.
 * - TemplateChildrenAddedAndDropped last, on content of its own made again in a subfolder (MakeContent): it needs the content's map open,
 *   which LevelInstance closed, and it drops IC_Child from Base's template.
 * Deletion (the plain entity's children saved in packages of their own), NestedPrefabsTwoLevels (content of its own) and
 * DropAllListsRenamedPrefabOldPath (no map) are tests of their own.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataIncrementalComposeSharedContentTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.IncrementalCompose.SharedContent", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataIncrementalComposeSharedContentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::IncrementalCompose;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("IncrementalShared"));
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), /*bPlainChildExternal*/ false, Content));

	// A world Refresh reads the map and the prefabs it places, composing the world store and each prefab's template store, and refreshes the
	// redirects mirrored onto the generated structs once for all of them (Compose::Private::FComposeInputsSyncScope). On the content of
	// MakeContent, with every prefab dropped first so that the Refresh reads Base and Derived again: one refresh, not one for the world and one
	// per prefab read.
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.OneInputsRefreshPerRead"), [&]() -> bool
	{
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(Content.World());
		UEntityClassMetaData::Get()->Reset();
		const int64 Before = Tests::Hooks::GetWorkCounts().NumComposeInputsRefreshes;
		const FComposeWork BeforeWork = FComposeWork::Now();
		WorldMetaData->Refresh();
		const int64 Refreshes = Tests::Hooks::GetWorkCounts().NumComposeInputsRefreshes - Before;
		const FComposeWork Work = FComposeWork::Now().Since(BeforeWork);
		AddInfo(FString::Printf(TEXT("The Refresh: %lld refreshes of the redirects, %s."), Refreshes, *Work.ToString()));
		TestTrue(TEXT("The Refresh composed the world store and the prefabs it read (Base, Derived)"), Work.NumBatches >= 3);
		TestEqual(TEXT("The Refresh refreshes the redirects once"), Refreshes, int64(1));
		TestEqual(TEXT("The store reads I_Derived's child"), ReadEntity(WorldMetaData->GetStore(), Content.DerivedInstanceChildPath), FString(TEXT("sort 3, x 1.0, issues None")));
		return true;
	});

	// One entity package saved, on the content of MakeContent: the plain entity I_Plain's mesh sort set to 6 and I_Plain's package saved (its
	// child P_Child saved inline in that package). Only I_Plain and what is under it in the tree are composed (as many as the store holds
	// there), and the result equals a full compose; the metadata reads the new sort 6. Saved again without a change: nothing is composed.
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.SingleEntityPackage"), [&]() -> bool
	{
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(Content.World());
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		CheckEqualsFullCompose(*this, TEXT("After the map's Refresh"), *WorldMetaData);

		verse::entity* Plain = Content.Find(Content.PlainName);
		verse::mesh_component* Mesh = Plain != nullptr ? FindComponent<verse::mesh_component>(*Plain) : nullptr;
		UTEST_NOT_NULL("I_Plain's mesh", Mesh);
		SetInt64("TranslucencySortPriority", 6, *Mesh);
		Plain->GetPackage()->MarkPackageDirty();
		const int32 Expected = CountSubtree(Store, Content.PlainPath);
		const FComposeWork Before = FComposeWork::Now();
		UTEST_TRUE("I_Plain's package saved", UEditorLoadingAndSavingUtils::SavePackages({ Plain->GetPackage() }, /*bOnlyDirty*/ false));
		const FComposeWork Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("The save: %s; I_Plain and below: %d of %d entities."), *Work.ToString(), Expected, Store.Num()));
		TestTrue(TEXT("I_Plain has a child in the store"), Expected >= 2);
		TestEqual(TEXT("Only I_Plain and what is below it are composed"), Work.NumComposed, int64(Expected));
		TestEqual(TEXT("Every entity dirty is composed, once"), Work.NumDirty, Work.NumComposed);
		TestEqual(TEXT("The metadata reads I_Plain's new sort"), ReadEntity(Store, Content.PlainPath), FString(TEXT("sort 6, x 0.0, issues None")));
		CheckEqualsFullCompose(*this, TEXT("After I_Plain's package saved"), *WorldMetaData);

		// Saved again without a change: nothing is composed
		Plain->GetPackage()->MarkPackageDirty();
		const FComposeWork BeforeAgain = FComposeWork::Now();
		UTEST_TRUE("I_Plain's package saved again", UEditorLoadingAndSavingUtils::SavePackages({ Plain->GetPackage() }, /*bOnlyDirty*/ false));
		const FComposeWork Again = FComposeWork::Now().Since(BeforeAgain);
		AddInfo(FString::Printf(TEXT("Saved again unchanged: %s."), *Again.ToString()));
		TestEqual(TEXT("A save that changes nothing composes nothing"), Again.NumComposed, int64(0));
		CheckEqualsFullCompose(*this, TEXT("After I_Plain's package saved unchanged"), *WorldMetaData);
		return true;
	});

	// A property redirect registered after the prefabs were read, then a package of the map saved, on the content of MakeContent: the redirect
	// removes the mesh's TranslucencySortPriority (FScopedSortRemovedRedirect), so loading drops every saved sort, the prefabs' included. Then
	// I_Plain's package is saved. The save syncs what composing reads first (UEntityClassMetaData::SyncComposeInputs): the prefabs read before
	// the redirect are dropped and read again, and every entity of the store composes again and is reported Updated, not only I_Plain's.
	// I_Derived's IC_Child, which nothing saved, reads what a fresh read of the map gives (Derived's sort 3 dropped), not the cached Derived's.
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.RedirectRegisteredThenSave"), [&]() -> bool
	{
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(Content.World());
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		TestEqual(TEXT("Before: I_Derived's child reads Derived's sort"), ReadEntity(Store, Content.DerivedInstanceChildPath), FString(TEXT("sort 3, x 1.0, issues None")));

		const FScopedSortRemovedRedirect Redirect;
		UTEST_FALSE("The sort redirect is registered", Redirect.Redirects.IsEmpty());
		verse::entity* Plain = Content.Find(Content.PlainName);
		UTEST_NOT_NULL("I_Plain", Plain);
		Plain->GetPackage()->MarkPackageDirty();
		FString Live;
		{
			FScopedStoreChanges Changes(*WorldMetaData);
			UTEST_TRUE("I_Plain's package saved", UEditorLoadingAndSavingUtils::SavePackages({ Plain->GetPackage() }, /*bOnlyDirty*/ false));
			AddInfo(FString::Printf(TEXT("The save: %d broadcasts, %d updated of %d entities."), Changes.NumBroadcasts, Changes.Changes.Updated.Num(), Store.Num()));
			TestTrue(TEXT("The save reports I_Derived Updated, though nothing of it was saved"), Changes.ListsUpdated(Store, Content.DerivedInstancePath));
			TestTrue(TEXT("The save reports I_Derived's child Updated"), Changes.ListsUpdated(Store, Content.DerivedInstanceChildPath));
			TestTrue(TEXT("The save reports I_Base Updated"), Changes.ListsUpdated(Store, Content.BaseInstancePath));
			Live = ReadEntity(Store, Content.DerivedInstanceChildPath);
		}
		const FString Fresh = ReadEntityFromFreshRead(Content, Content.DerivedInstanceChildPath);
		AddInfo(FString::Printf(TEXT("I_Derived's child after the save: '%s'; a fresh read: '%s'."), *Live, *Fresh));
		TestNotEqual(TEXT("Canary: the redirect changes what a fresh read gives"), Fresh, FString(TEXT("sort 3, x 1.0, issues None")));
		TestEqual(TEXT("I_Derived's child reads what a fresh read gives"), Live, Fresh);
		return true;
	});

	// The redirect was removed at the end of the check, and the mirrored redirects refreshed (FScopedSortRemovedRedirect), but the world
	// store and the prefabs cached since were composed under it: a Refresh composes them again under the inputs as they are now, as
	// MakeContent left them
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.SharedContent.InputsRefreshedAfterSave"), [&]() -> bool
	{
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(Content.World());
		UTEST_NOT_NULL("World metadata", WorldMetaData);
		WorldMetaData->Refresh();
		return true;
	});

	// The same redirect with no package saved, then the check a plugin mount or a module load asks for
	// (UEntityWorldMetaData::CheckComposeInputsOnNextTick), on the next tick: every entity composes again and is reported Updated in one change
	// set, and I_Derived's IC_Child reads what a fresh read gives. A second check with nothing changed composes nothing and broadcasts nothing.
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.RedirectRegisteredThenChecked"), [&]() -> bool
	{
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(Content.World());
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

		const FScopedSortRemovedRedirect Redirect;
		UTEST_FALSE("The sort redirect is registered", Redirect.Redirects.IsEmpty());
		FString Live;
		{
			FScopedStoreChanges Changes(*WorldMetaData);
			WorldMetaData->CheckComposeInputsOnNextTick();
			TestEqual(TEXT("Nothing is composed before the tick"), Changes.NumBroadcasts, 0);
			UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
			AddInfo(FString::Printf(TEXT("The check: %d broadcasts, %d updated of %d entities."), Changes.NumBroadcasts, Changes.Changes.Updated.Num(), Store.Num()));
			TestEqual(TEXT("The check broadcasts one change set"), Changes.NumBroadcasts, 1);
			TestEqual(TEXT("The check reports every entity Updated"), Changes.Changes.Updated.Num(), Store.Num());
			Live = ReadEntity(Store, Content.DerivedInstanceChildPath);
		}
		{
			FScopedStoreChanges Changes(*WorldMetaData);
			const FComposeWork Before = FComposeWork::Now();
			WorldMetaData->CheckComposeInputsOnNextTick();
			UE::EntityMetaData::Tests::Utils::NotifyPendingPackageChanges();
			TestEqual(TEXT("Checked again with nothing changed: nothing broadcast"), Changes.NumBroadcasts, 0);
			TestEqual(TEXT("Checked again with nothing changed: nothing composed"), FComposeWork::Now().Since(Before).NumComposed, int64(0));
		}
		const FString Fresh = ReadEntityFromFreshRead(Content, Content.DerivedInstanceChildPath);
		AddInfo(FString::Printf(TEXT("I_Derived's child after the check: '%s'; a fresh read: '%s'."), *Live, *Fresh));
		TestNotEqual(TEXT("Canary: the redirect changes what a fresh read gives"), Fresh, FString(TEXT("sort 3, x 1.0, issues None")));
		TestEqual(TEXT("I_Derived's child reads what a fresh read gives"), Live, Fresh);
		return true;
	});

	// The redirect was removed at the end of the check, and the mirrored redirects refreshed (FScopedSortRemovedRedirect), but the world
	// store and the prefabs cached since were composed under it: a Refresh composes them again under the inputs as they are now, as
	// MakeContent left them
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.SharedContent.InputsRefreshedAfterCheck"), [&]() -> bool
	{
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(Content.World());
		UTEST_NOT_NULL("World metadata", WorldMetaData);
		WorldMetaData->Refresh();
		return true;
	});

	// A read in the middle of a batch, on the content of MakeContent. A store is read from the saved map; then the prefab Base's template child
	// IC_Child is moved to x 4 and Base saved, which that store does not hear. The check marks the instances of Base's dropped classes
	// (FindInstancesOfClasses, MarkUpdated).
	// - ComposeEntity on IC_Child under I_Base (an instance of Base) composes I_Base first, then IC_Child, and nothing else; IC_Child then
	//   reads what a fresh read of the map gives (sort 7, x 4).
	// - The rest of the batch (ComposeDirtyEntities) composes the other dirty entities, each once: every dirty entity is composed exactly once in
	//   all. The store then equals a fresh read of the map composed whole.
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.MidBatchRead"), [&]() -> bool
	{
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		auto ReadMap = [&Content, ClassMetaData](FEntityMetaDataStore& OutStore)
		{
			FScanOptions Options;
			Options.ClassProvider = ClassMetaData;
			ScanPackageMetaData(FPackageName::LongPackageNameToFilename(Content.MapPath, FPackageName::GetMapPackageExtension()), FName(*Content.MapPath), Options, OutStore);
			Compose::ComposeDirtyEntities(ClassMetaData, OutStore);
		};
		FEntityMetaDataStore Store;
		ReadMap(Store);
		TestEqual(TEXT("A store read and composed has nothing dirty"), Store.NumComposeDirty(), 0);
		TestEqual(TEXT("Before: IC_Child"), ReadEntity(Store, Content.BaseInstanceChildPath), FString(TEXT("sort 7, x 1.0, issues None")));

		TArray<FTopLevelAssetPath> Dropped;
		const FDelegateHandle Handle = ClassMetaData->OnClassesInvalidated().AddLambda([&Dropped](TConstArrayView<FTopLevelAssetPath> ClassPaths)
		{
			Dropped.Append(ClassPaths.GetData(), ClassPaths.Num());
		});
		verse::entity* Child = Content.TemplateChild(*Content.Base);
		const bool bMoved = Child != nullptr && MoveEntity(4.0, *Child);
		const bool bSaved = bMoved && UE::EntityMetaData::Tests::Utils::SavePrefab(*Content.Base);
		ClassMetaData->OnClassesInvalidated().Remove(Handle);
		UTEST_TRUE("Base's child moved and Base saved", bSaved);
		TArray<FEntityMetaDataId> Instances;
		Read::FindInstancesOfClasses(Store, Dropped, Instances);
		Store.MarkUpdated(Instances);
		const int32 NumDirty = Store.NumComposeDirty();
		AddInfo(FString::Printf(TEXT("%d classes dropped, %d instances, %d entities dirty of %d."), Dropped.Num(), Instances.Num(), NumDirty, Store.Num()));
		TestEqual(TEXT("The instances and what is below them are dirty"), NumDirty, CountSubtree(Store, Content.BaseInstancePath) + CountSubtree(Store, Content.DerivedInstancePath));

		const FEntityMetaDataId ChildId = Store.FindEntity(Content.BaseInstanceChildPath);
		UTEST_TRUE("IC_Child is dirty", Store.IsComposeDirty(ChildId));
		FComposeWork Before = FComposeWork::Now();
		Tests::Hooks::ComposeEntity(ChildId, ClassMetaData, Store);
		FComposeWork Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("The read: %s."), *Work.ToString()));
		TestEqual(TEXT("The read composes I_Base, then IC_Child"), Work.NumComposed, int64(2));
		TestFalse(TEXT("I_Base is composed"), Store.IsComposeDirty(Store.FindEntity(Content.BaseInstancePath)));
		TestTrue(TEXT("I_Derived is still dirty"), Store.IsComposeDirty(Store.FindEntity(Content.DerivedInstancePath)));
		FEntityMetaDataStore Fresh;
		ReadMap(Fresh);
		TestEqual(TEXT("IC_Child reads what a fresh read gives"), ReadEntity(Store, Content.BaseInstanceChildPath), ReadEntity(Fresh, Content.BaseInstanceChildPath));
		TestEqual(TEXT("IC_Child reads Base's new translation"), ReadEntity(Store, Content.BaseInstanceChildPath), FString(TEXT("sort 7, x 4.0, issues None")));

		Before = FComposeWork::Now();
		Compose::ComposeDirtyEntities(ClassMetaData, Store);
		Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("The rest of the batch: %s."), *Work.ToString()));
		TestEqual(TEXT("The rest of the batch composes the other dirty entities"), Work.NumComposed, int64(NumDirty - 2));
		TestEqual(TEXT("Nothing is left dirty"), Store.NumComposeDirty(), 0);

		TMap<FString, FString> Incremental;
		Tests::DescribeComposedStore(Store, ClassMetaData, Incremental);
		TMap<FString, FString> Full;
		Tests::DescribeComposedStore(Fresh, ClassMetaData, Full);
		TArray<FString> Diffs;
		Tests::DiffComposedStoreDescriptions(Incremental, Full, Diffs);
		for (int32 Index = 0; Index < FMath::Min(Diffs.Num(), 10); ++Index)
		{
			AddError(FString::Printf(TEXT("Differs from a fresh read composed whole: %s"), *Diffs[Index]));
		}
		TestEqual(TEXT("The store equals a fresh read of the map composed whole"), Diffs.Num(), 0);
		return true;
	});

	// MidBatchRead left IC_Child, the child entity in Base's template, at x 4: moved back to x 1, as MakeContent made it, and Base saved
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.SharedContent.BaseChildMovedBack"), [&]() -> bool
	{
		verse::entity* Child = Content.TemplateChild(*Content.Base);
		UTEST_TRUE("Base's child moved back to x 1 and Base saved", Child != nullptr && MoveEntity(1.0, *Child) && UE::EntityMetaData::Tests::Utils::SavePrefab(*Content.Base));
		return true;
	});

	// A prefab and its instances, on the content of MakeContent: IC_Child, the child entity in the prefab Base's template, moved to x 5 and Base
	// saved. Base's classes are dropped with Derived's (Derived derives from Base), so I_Base (an instance of Base) and I_Derived (an instance
	// of Derived) are composed again with everything under them, and nothing else (the plain entity I_Plain stays); the result equals a full
	// compose. Both IC_Child entities read the new translation and keep their sorts:
	// - I_Base's IC_Child (a record: I_Base's package overrides the sort): sort 7, x 5 (I_Base's own sort, Base's translation).
	// - I_Derived's IC_Child (template-only): sort 3, x 5 (Derived's sort, Base's translation through Derived).
	// The check guards that the instances of a dropped class are found and composed again.
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.PrefabAndInstances"), [&]() -> bool
	{
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(Content.World());
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		TestEqual(TEXT("Before: I_Base's child"), ReadEntity(Store, Content.BaseInstanceChildPath), FString(TEXT("sort 7, x 1.0, issues None")));
		TestEqual(TEXT("Before: I_Derived's child"), ReadEntity(Store, Content.DerivedInstanceChildPath), FString(TEXT("sort 3, x 1.0, issues None")));

		verse::entity* Child = Content.TemplateChild(*Content.Base);
		UTEST_TRUE("Base's child moved", Child != nullptr && MoveEntity(5.0, *Child));
		const int32 Expected = CountSubtree(Store, Content.BaseInstancePath) + CountSubtree(Store, Content.DerivedInstancePath);
		TSet<FSoftObjectPath> ExpectedPaths;
		AddSubtreePaths(Store, Content.BaseInstancePath, ExpectedPaths);
		AddSubtreePaths(Store, Content.DerivedInstancePath, ExpectedPaths);
		const FComposeWork Before = FComposeWork::Now();
		Tests::Hooks::StartCapturingComposedEntities();
		const bool bSaved = UE::EntityMetaData::Tests::Utils::SavePrefab(*Content.Base);
		const TArray<FSoftObjectPath> Composed = Tests::Hooks::TakeCapturedComposedEntities();
		UTEST_TRUE("Base saved", bSaved);
		const FComposeWork Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("Base's save: %s; I_Base and I_Derived with what is below them: %d of %d entities."), *Work.ToString(), Expected, Store.Num()));
		TestTrue(TEXT("The instances are composed again"), Work.NumComposed >= Expected);
		TestTrue(TEXT("Not the whole store"), Expected < Store.Num());
		CheckComposedOnly(*this, Store, Composed, ExpectedPaths);
		TestEqual(TEXT("I_Base's child follows Base"), ReadEntity(Store, Content.BaseInstanceChildPath), FString(TEXT("sort 7, x 5.0, issues None")));
		TestEqual(TEXT("I_Derived's child follows Base through Derived"), ReadEntity(Store, Content.DerivedInstanceChildPath), FString(TEXT("sort 3, x 5.0, issues None")));
		CheckEqualsFullCompose(*this, TEXT("After Base saved"), *WorldMetaData);
		return true;
	});

	// A base prefab, a prefab derived from it and an instance saved in one save, on the content of MakeContent: IC_Child (the child entity in
	// the prefab Base's template) moved to x 6, IC_Child's sort set to 13 in the derived prefab Derived and to 17 in I_Base (an instance of
	// Base), and the three packages saved in one call. Each commit composes what it marked. At the end the metadata reads every change:
	// I_Base's IC_Child reads sort 17, x 6 (its own sort, Base's translation); I_Derived's reads sort 13, x 6 (Derived's sort, Base's
	// translation). The result equals a full compose.
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.BaseDerivedAndInstanceInOneSave"), [&]() -> bool
	{
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(Content.World());
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

		verse::entity* BaseChild = Content.TemplateChild(*Content.Base);
		UTEST_TRUE("Base's child moved", BaseChild != nullptr && MoveEntity(6.0, *BaseChild));
		FKismetEditorUtilities::CompileBlueprint(Content.Base, EBlueprintCompileOptions::SkipSave);
		FKismetEditorUtilities::CompileBlueprint(Content.Derived, EBlueprintCompileOptions::SkipSave);
		verse::entity* DerivedChild = Content.TemplateChild(*Content.Derived);
		verse::mesh_component* DerivedMesh = DerivedChild != nullptr ? FindComponent<verse::mesh_component>(*DerivedChild) : nullptr;
		UTEST_NOT_NULL("Derived's child mesh", DerivedMesh);
		SetInt64("TranslucencySortPriority", 13, *DerivedMesh);
		verse::entity* BaseInstance = Content.Find(Content.BaseInstanceName);
		verse::entity* BaseInstanceChild = BaseInstance != nullptr ? FindNamedChild(*BaseInstance, Content.ChildName) : nullptr;
		verse::mesh_component* InstanceMesh = BaseInstanceChild != nullptr ? FindComponent<verse::mesh_component>(*BaseInstanceChild) : nullptr;
		UTEST_NOT_NULL("I_Base's child mesh", InstanceMesh);
		SetInt64("TranslucencySortPriority", 17, *InstanceMesh);
		BaseInstance->GetPackage()->MarkPackageDirty();
		const FComposeWork Before = FComposeWork::Now();
		UTEST_TRUE("Base, Derived and I_Base saved in one call", CompileAndSave({ Content.Base, Content.Derived }, { BaseInstance->GetPackage() }));
		const FComposeWork Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("The save: %s; store of %d entities."), *Work.ToString(), Store.Num()));
		TestEqual(TEXT("Every entity dirty is composed, once"), Work.NumDirty, Work.NumComposed);
		TestEqual(TEXT("I_Base's child: its own sort, Base's translation"), ReadEntity(Store, Content.BaseInstanceChildPath), FString(TEXT("sort 17, x 6.0, issues None")));
		TestEqual(TEXT("I_Derived's child: Derived's sort, Base's translation"), ReadEntity(Store, Content.DerivedInstanceChildPath), FString(TEXT("sort 13, x 6.0, issues None")));
		CheckEqualsFullCompose(*this, TEXT("After the one save"), *WorldMetaData);
		return true;
	});

	// A level instance. Content: the map of MakeContent, called LI_Sub here, which places I_Base, an instance of the prefab Base; and a map
	// LI_Main that places LI_Sub as a level instance and I_MainBase, an instance of Base of its own. The level instance's entities are not in
	// LI_Main's store (Tests::Utils::GetUnscannedLevelPackages), so saving Base composes I_MainBase and what is under it only, and the
	// result equals a full compose.
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.LevelInstance"), [&]() -> bool
	{
		const FString SubPath = Content.MapPath;

		const FString MainPath = Content.Folder / TEXT("IC_LevelInstanceMain");
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UTEST_TRUE("LI_Main saved empty", UEditorLoadingAndSavingUtils::SaveMap(World, MainPath));
		World = GEditor->GetEditorWorldContext().World();
		const TSoftObjectPtr<UWorld> SubWorld(FSoftObjectPath(SubPath + TEXT(".") + FPackageName::GetShortName(SubPath)));
		ALevelInstance* LevelInstance = World->SpawnActor<ALevelInstance>(FVector(1000.0, 0.0, 0.0), FRotator::ZeroRotator, FActorSpawnParameters());
		UTEST_TRUE("Level instance placed", LevelInstance != nullptr && LevelInstance->SetWorldAsset(SubWorld));
		verse::entity* MainInstance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(Content.Base->GeneratedClass)).SetEntityName(TEXT("I_MainBase")));
		UTEST_NOT_NULL("LI_Main's own instance of Base placed", MainInstance);
		const FSoftObjectPath MainInstancePath(MainInstance);
		UTEST_TRUE("LI_Main saved", UEditorLoadingAndSavingUtils::SaveMap(World, MainPath));
		UTEST_TRUE("Its packages saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Content.Folder }, /*bSaveMapPackages*/ true));
		World = GEditor->GetEditorWorldContext().World();
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("World metadata", WorldMetaData);
		WorldMetaData->FlushPendingPackageChanges();
		WorldMetaData->Refresh();
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		int32 NumSubEntities = 0;
		Store.ForEachEntity([&Store, &SubPath, &NumSubEntities](FEntityMetaDataId Id)
		{
			NumSubEntities += Store.GetPackageName(Id).ToString().StartsWith(SubPath) ? 1 : 0;
		});
		TestEqual(TEXT("LI_Main's store holds no entity of LI_Sub"), NumSubEntities, 0);

		verse::entity* Child = Content.TemplateChild(*Content.Base);
		UTEST_TRUE("Base's child moved", Child != nullptr && MoveEntity(9.0, *Child));
		const int32 Expected = CountSubtree(Store, MainInstancePath);
		TSet<FSoftObjectPath> ExpectedPaths;
		AddSubtreePaths(Store, MainInstancePath, ExpectedPaths);
		const FComposeWork Before = FComposeWork::Now();
		Tests::Hooks::StartCapturingComposedEntities();
		const bool bSaved = UE::EntityMetaData::Tests::Utils::SavePrefab(*Content.Base);
		const TArray<FSoftObjectPath> Composed = Tests::Hooks::TakeCapturedComposedEntities();
		UTEST_TRUE("Base saved", bSaved);
		const FComposeWork Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("Base's save: %s; LI_Main's instance and below: %d of %d entities."), *Work.ToString(), Expected, Store.Num()));
		TestTrue(TEXT("LI_Main's instance is composed again"), Work.NumComposed >= Expected);
		TestTrue(TEXT("Not the whole store"), Expected < Store.Num());
		CheckComposedOnly(*this, Store, Composed, ExpectedPaths);
		CheckEqualsFullCompose(*this, TEXT("After Base saved, LI_Main open"), *WorldMetaData);
		return true;
	});

	// A prefab whose change adds and drops template children, on the content of MakeContent:
	// - the prefab Base gains a template child IC_Second (sort 12) and is saved: I_Base (an instance of Base) and I_Derived (an instance of
	//   the derived prefab Derived) list IC_Second with sort 12, from their prefab levels only (template-only).
	// - Base then drops its template child IC_Child and is saved: I_Base's IC_Child (a record I_Base's package still holds) is
	//   TemplateChildMissing and no longer listed, nor is I_Derived's IC_Child.
	// Each result equals a full compose.
	RunSubCheck(*this, TEXT("Parity.IncrementalCompose.TemplateChildrenAddedAndDropped"), [&]() -> bool
	{
		// Content of its own, made again in a subfolder: the content's map is no longer open (LevelInstance opened LI_Main), and this check
		// drops IC_Child from Base's template
		FContent TemplateContent;
		UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath() / TEXT("TemplateChildren"), /*bPlainChildExternal*/ false, TemplateContent));
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(TemplateContent.World());
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();

		verse::entity* Second = UE::SceneGraphAPI::CreateEntity(TemplateOf(*TemplateContent.Base), verse::entity::StaticClass(), FName(TEXT("IC_Second")));
		UTEST_TRUE("Base gains IC_Second with a mesh", Second != nullptr && AddMesh(12, *Second) != nullptr);
		const FString SecondName = Second->GetFName().ToString();
		FComposeWork Before = FComposeWork::Now();
		UTEST_TRUE("Base saved with IC_Second", UE::EntityMetaData::Tests::Utils::SavePrefab(*TemplateContent.Base));
		FComposeWork Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("Base saved with IC_Second: %s."), *Work.ToString()));
		const FSoftObjectPath BaseSecond(TemplateContent.BaseInstancePath.ToString() + TEXT(".") + SecondName);
		const FSoftObjectPath DerivedSecond(TemplateContent.DerivedInstancePath.ToString() + TEXT(".") + SecondName);
		AddInfo(FString::Printf(TEXT("I_Base's IC_Second reads: %s; I_Derived's: %s."), *ReadEntity(Store, BaseSecond), *ReadEntity(Store, DerivedSecond)));
		TestTrue(TEXT("I_Base lists IC_Second, with its sort"), ReadEntity(Store, BaseSecond).StartsWith(TEXT("sort 12,")));
		TestTrue(TEXT("I_Derived lists IC_Second, with its sort"), ReadEntity(Store, DerivedSecond).StartsWith(TEXT("sort 12,")));
		CheckEqualsFullCompose(*this, TEXT("After Base gained IC_Second"), *WorldMetaData);

		verse::entity* Template = TemplateOf(*TemplateContent.Base);
		verse::entity* Child = TemplateContent.TemplateChild(*TemplateContent.Base);
		UTEST_TRUE("Base drops IC_Child", Template != nullptr && Child != nullptr && UE::SceneGraphAPI::RemoveOwnedEntity(Template, Child));
		Before = FComposeWork::Now();
		UTEST_TRUE("Base saved without IC_Child", UE::EntityMetaData::Tests::Utils::SavePrefab(*TemplateContent.Base));
		Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("Base saved without IC_Child: %s."), *Work.ToString()));
		TestTrue(TEXT("I_Base's IC_Child is TemplateChildMissing"), EnumHasAnyFlags(RecordIssues(Store, TemplateContent.BaseInstanceChildPath), EIssue::TemplateChildMissing));
		TestEqual(TEXT("I_Base no longer lists IC_Child"), ReadEntity(Store, TemplateContent.BaseInstanceChildPath), FString(TEXT("not listed")));
		TestEqual(TEXT("I_Derived no longer lists IC_Child"), ReadEntity(Store, TemplateContent.DerivedInstanceChildPath), FString(TEXT("not listed")));
		CheckEqualsFullCompose(*this, TEXT("After Base dropped IC_Child"), *WorldMetaData);
		return true;
	});
	return true;
}

/**
 * Deletions, on the content of MakeContent with bPlainChildExternal: the plain entity I_Plain's child P_Child and P_Child's child
 * P_Grandchild are each saved in their own package. The packages are deleted in turn (the world metadata's deletion path):
 * - P_Child's package: P_Grandchild leaves the store with P_Child (P_Grandchild's package no longer counts once its owner P_Child is
 *   gone, as in a full read), and nothing is composed again.
 * - P_Grandchild's package (already gone from the store).
 * - the map's package, which holds I_Plain, I_Base and the other entities of the map: the store is then empty.
 * Each deletion composes only what stays under the entities the deleted package held. Each package's file is deleted before the world
 * metadata is told, as the editor deletes it; each result equals a fresh scan of what is left on disk, composed whole.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataIncrementalComposeDeletionTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Parity.IncrementalCompose.Deletion", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataIncrementalComposeDeletionTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::IncrementalCompose;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("IncrementalDeletion"));
	FContent Content;
	UTEST_TRUE("Content made", MakeContent(*this, TestContent.GetPackagePath(), /*bPlainChildExternal*/ true, Content));
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(Content.World());
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	UTEST_TRUE("P_Grandchild is in the store", Store.IsValid(Store.FindEntity(Content.PlainGrandchildPath)));
	const FName PlainPackage = Store.GetPackageName(Store.FindEntity(Content.PlainPath));
	const FName PlainChildPackage = Store.GetPackageName(Store.FindEntity(Content.PlainChildPath));
	const FName GrandchildPackage = Store.GetPackageName(Store.FindEntity(Content.PlainGrandchildPath));
	AddInfo(FString::Printf(TEXT("I_Plain in '%s', P_Child in '%s', P_Grandchild in '%s'."), *PlainPackage.ToString(), *PlainChildPackage.ToString(), *GrandchildPackage.ToString()));
	UTEST_TRUE("P_Child and P_Grandchild are saved in packages of their own", PlainPackage != PlainChildPackage && PlainChildPackage != GrandchildPackage && GrandchildPackage != PlainPackage);

	// What stays below a deleted package's entities: the entities of other packages whose parent it holds, with everything below them,
	// but for an entity saved in its own package by a parent that saves its owned entities in their own packages: that package stops
	// counting with its owner (a full read no longer reads it) and leaves the store with it
	auto CountKeptBelow = [&Store](FName Package)
	{
		int32 Count = 0;
		Store.ForEachEntity([&Store, &Count, Package](FEntityMetaDataId Id)
		{
			const FEntityMetaDataId Parent = Store.GetParent(Id);
			const bool bLeavesWithOwner = Parent.IsSet() && Store.GetRecord(Id).bExternalPackage && Store.GetRecord(Parent).bHasExternalChildren;
			if (Store.GetPackageName(Id) != Package && Parent.IsSet() && Store.GetPackageName(Parent) == Package && !bLeavesWithOwner)
			{
				Store.ForEachInSubtree(Id, [&Count](FEntityMetaDataId)
				{
					++Count;
				});
			}
		});
		return Count;
	};

	// The last package deleted, I_Plain's, is the map's own: the fresh scan of CheckEqualsFullCompose then finds no file for the map
	AddExpectedMessagePlain(TEXT("as a package"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	for (const FName Package : { PlainChildPackage, GrandchildPackage, PlainPackage })
	{
		const int32 Expected = CountKeptBelow(Package);
		const int32 NumBefore = Store.Num();
		// Deleted on disk too, as the editor deletes it, so that a fresh scan reads what the world store keeps
		FString PackageFilename;
		if (FPackageName::DoesPackageExist(Package.ToString(), &PackageFilename))
		{
			TestTrue(*FString::Printf(TEXT("'%s' deleted: its file is deleted"), *Package.ToString()), IFileManager::Get().Delete(*PackageFilename, /*RequireExists*/ false, /*EvenReadOnly*/ true, /*Quiet*/ true));
		}
		const FComposeWork Before = FComposeWork::Now();
		WorldMetaData->UpdateStoreForDeletedPackage(Package);
		const FComposeWork Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("'%s' deleted: %s; %d entities left of %d, %d kept below its entities."), *Package.ToString(), *Work.ToString(), Store.Num(), NumBefore, Expected));
		TestFalse(*FString::Printf(TEXT("'%s' deleted: its entities are gone"), *Package.ToString()), Store.HasPackage(Package));
		TestEqual(*FString::Printf(TEXT("'%s' deleted: only what stays below its entities is composed again"), *Package.ToString()), Work.NumComposed, int64(Expected));
		if (Package == PlainChildPackage)
		{
			// P_Child saved P_Grandchild in a package of its own: with P_Child gone, that package no longer counts (a full read skips a
			// package none of whose entities has an owner saving its owned entities in their own packages, IsExternalEntityPackage) and
			// leaves the store too
			TestFalse(TEXT("P_Grandchild leaves with its owner P_Child"), Store.IsValid(Store.FindEntity(Content.PlainGrandchildPath)));
			TestFalse(TEXT("P_Grandchild's package leaves the store with its owner"), Store.HasPackage(GrandchildPackage));
			TestEqual(TEXT("Nothing stays below P_Child's package"), Expected, 0);
		}
		CheckEqualsFullCompose(*this, *FString::Printf(TEXT("After '%s' deleted"), *Package.ToString()), *WorldMetaData);
	}
	TestEqual(TEXT("Every package of the map deleted: the store is empty"), Store.Num(), 0);
	return true;
}

/**
 * Nested prefabs, issues at two levels reaching common descendants. Content: a prefab Inner whose template has a child entity E with a
 * mesh (sort 21) and a transform (x 1); a prefab Outer whose template holds an instance N of Inner and sets N's E's sort to 22; a map that
 * places O, an instance of Outer. Before any change, O's N.E reads sort 22, x 1.
 * - Inner's E moved to x 8 and Inner saved: Outer is dropped with Inner (Outer holds an instance of Inner), O is composed again, and O's
 *   N.E reads sort 22, x 8 (Outer's sort, Inner's translation).
 * - Inner saved without entity metadata (the package offset table off), then Outer too: each save composes O and everything under O
 *   again. O's N.E reads nothing (BaseUnavailable while Outer still has a record for N.E, RecordMissing once neither prefab has one). O is
 *   BaseUnavailable once Outer has no metadata.
 * - Inner and Outer saved with metadata again: O's N.E reads both prefabs again (sort 22, x 8).
 * Each result equals a full compose.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataIncrementalComposeNestedTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.IncrementalCompose.NestedPrefabsTwoLevels", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataIncrementalComposeNestedTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::IncrementalCompose;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("IncrementalNested"));
	const FString Folder = TestContent.GetPackagePath();
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Digits).Left(8);
	UEntityPrefab* Inner = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FString::Printf(TEXT("IC_Inner_%s"), *RunId), Folder / FString::Printf(TEXT("IC_Inner_%s"), *RunId));
	UTEST_NOT_NULL("Inner made", Inner);
	verse::entity* E = UE::SceneGraphAPI::CreateEntity(TemplateOf(*Inner), verse::entity::StaticClass(), FName(TEXT("IC_E")));
	UTEST_TRUE("Inner's E has a mesh and a transform", E != nullptr && AddMesh(21, *E) != nullptr && MoveEntity(1.0, *E));
	const FName EName = E->GetFName();
	UTEST_TRUE("Inner saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Inner));
	UEntityPrefab* Outer = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *FString::Printf(TEXT("IC_Outer_%s"), *RunId), Folder / FString::Printf(TEXT("IC_Outer_%s"), *RunId));
	UTEST_NOT_NULL("Outer made", Outer);
	verse::entity* N = UE::SceneGraphAPI::CreateEntity(TemplateOf(*Outer), Inner->GeneratedClass.Get(), FName(TEXT("IC_N")));
	UTEST_NOT_NULL("Outer holds an instance of Inner", N);
	const FName NName = N->GetFName();
	verse::entity* NE = FindNamedChild(*N, EName);
	verse::mesh_component* NEMesh = NE != nullptr ? FindComponent<verse::mesh_component>(*NE) : nullptr;
	UTEST_NOT_NULL("Outer's N has E's mesh", NEMesh);
	SetInt64("TranslucencySortPriority", 22, *NEMesh);
	UTEST_TRUE("Outer saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Outer));

	const FString MapPath = Folder / FString::Printf(TEXT("IC_NestedMap_%s"), *RunId);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* O = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(RootOfLevel(World), TSubclassOf<verse::entity>(Outer->GeneratedClass)).SetEntityName(TEXT("I_O")));
	UTEST_NOT_NULL("O placed", O);
	const FSoftObjectPath OPath(O);
	const FSoftObjectPath NEPath(OPath.ToString() + TEXT(".") + NName.ToString() + TEXT(".") + EName.ToString());
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	UTEST_TRUE("Its packages saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ Folder }, /*bSaveMapPackages*/ true));
	World = GEditor->GetEditorWorldContext().World();
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata", WorldMetaData);
	WorldMetaData->FlushPendingPackageChanges();
	WorldMetaData->Refresh();
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	TestEqual(TEXT("Before: O's N.E"), ReadEntity(Store, NEPath), FString(TEXT("sort 22, x 1.0, issues None")));

	verse::entity* InnerE = FindNamedChild(*TemplateOf(*Inner), EName);
	UTEST_TRUE("Inner's E moved", InnerE != nullptr && MoveEntity(8.0, *InnerE));
	FComposeWork Before = FComposeWork::Now();
	UTEST_TRUE("Inner saved again", UE::EntityMetaData::Tests::Utils::SavePrefab(*Inner));
	FComposeWork Work = FComposeWork::Now().Since(Before);
	AddInfo(FString::Printf(TEXT("Inner's save: %s; O and below: %d of %d entities."), *Work.ToString(), CountSubtree(Store, OPath), Store.Num()));
	TestTrue(TEXT("O is composed again"), Work.NumComposed >= CountSubtree(Store, OPath));
	TestEqual(TEXT("O's N.E: Inner's translation, Outer's sort"), ReadEntity(Store, NEPath), FString(TEXT("sort 22, x 8.0, issues None")));
	CheckEqualsFullCompose(*this, TEXT("After Inner saved"), *WorldMetaData);

	// Inner, then Outer, saved without entity metadata (the package offset table off): each level in turn has no metadata to fold from
	// The saving test settings turn the offset table on; the test turns the offset table off for these saves only
	IConsoleVariable* OffsetTable = IConsoleManager::Get().FindConsoleVariable(UE::EntityMetaData::Tests::Utils::SettingNames::PackageOffsetTable);
	UTEST_NOT_NULL("save.PackageOffsetTableEnabled exists", OffsetTable);
	{
		ON_SCOPE_EXIT
		{
			OffsetTable->Set(true, ECVF_SetByCode);
		};
		OffsetTable->Set(false, ECVF_SetByCode);
		AddExpectedErrorPlain(TEXT("was saved without entity metadata"), EAutomationExpectedErrorFlags::Contains, -1);
		AddExpectedErrorPlain(TEXT("is not usable"), EAutomationExpectedErrorFlags::Contains, -1);
		Before = FComposeWork::Now();
		UTEST_TRUE("Inner saved without metadata", UE::EntityMetaData::Tests::Utils::SavePrefab(*Inner));
		Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("Inner saved without metadata: %s; O's N.E reads: %s."), *Work.ToString(), *ReadEntity(Store, NEPath)));
		TestTrue(TEXT("O is composed again"), Work.NumComposed >= CountSubtree(Store, OPath));
		TestEqual(TEXT("O's N.E, whose Inner level has no metadata, reads nothing and is BaseUnavailable"), ReadEntity(Store, NEPath), FString(TEXT("sort -, x -, issues BaseUnavailable")));
		CheckEqualsFullCompose(*this, TEXT("After Inner saved without metadata"), *WorldMetaData);

		Before = FComposeWork::Now();
		UTEST_TRUE("Outer saved without metadata", UE::EntityMetaData::Tests::Utils::SavePrefab(*Outer));
		Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("Outer saved without metadata: %s; O reads: %s; O's N.E reads: %s."), *Work.ToString(), *ReadEntity(Store, OPath), *ReadEntity(Store, NEPath)));
		TestTrue(TEXT("O is composed again"), Work.NumComposed >= CountSubtree(Store, OPath));
		TestTrue(TEXT("O, whose prefab has no metadata, is BaseUnavailable"), EnumHasAnyFlags(RecordIssues(Store, OPath), EIssue::BaseUnavailable));
		TestTrue(TEXT("O's N.E, below both levels, reads nothing and has an issue"), ReadEntity(Store, NEPath).StartsWith(TEXT("sort -, x -,")) && !ReadEntity(Store, NEPath).EndsWith(TEXT("issues None")));
		CheckEqualsFullCompose(*this, TEXT("After Outer saved without metadata"), *WorldMetaData);

		OffsetTable->Set(true, ECVF_SetByCode);
		Before = FComposeWork::Now();
		UTEST_TRUE("Inner and Outer saved with metadata again", CompileAndSave({ Inner, Outer }));
		Work = FComposeWork::Now().Since(Before);
		AddInfo(FString::Printf(TEXT("Inner and Outer saved with metadata again: %s; O's N.E reads: %s."), *Work.ToString(), *ReadEntity(Store, NEPath)));
		TestEqual(TEXT("O's N.E reads both levels again"), ReadEntity(Store, NEPath), FString(TEXT("sort 22, x 8.0, issues None")));
		CheckEqualsFullCompose(*this, TEXT("After Inner and Outer saved with metadata again"), *WorldMetaData);
	}
	return true;
}

/**
 * A drop of every cached class lists the old paths of the renamed prefabs read so far, by which instances saved before the rename name them.
 * Content: a prefab IC_Lorry whose template has a mesh component, saved and left loaded, and the package IC_Truck as renaming IC_Truck to
 * IC_Lorry leaves it: a redirector of the asset to IC_Lorry and one of the class to IC_Lorry's class. IC_Truck's class path is read (FindOrLoad
 * follows the redirector to IC_Lorry's class and keeps the redirect; reading the mesh record makes the generated struct of the mesh component),
 * then a redirect of the mesh component's sort property is registered (FScopedSortRemovedRedirect) and what composing reads is synced
 * (UEntityClassMetaData::SyncComposeInputs): the redirect is mirrored onto that generated struct, the record read revision moves, and IC_Lorry,
 * composed under the inputs before the redirect, is dropped with every cached class. Without a generated struct of the mesh component the
 * redirect changes nothing composing reads and nothing is dropped, which is why the template has a mesh.
 *
 * Outcome: the drop's OnClassesInvalidated lists IC_Lorry's class path and IC_Truck's old class path. A world store holding an instance saved
 * before the rename names IC_Truck's path (the scan applies core redirects only) and finds the instance by that path only
 * (Read::FindInstancesOfClasses): without the old path in the drop, the instance is not composed again, nothing reads IC_Truck's path again,
 * and a later save of IC_Lorry reaches no instance of it. Once IC_Truck's path is read again, a change of IC_Lorry's package lists IC_Truck's
 * path too (UEntityClassMetaData::InvalidatePackages).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataIncrementalComposeDropListsRedirectsTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.IncrementalCompose.DropAllListsRenamedPrefabOldPath", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataIncrementalComposeDropListsRedirectsTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::IncrementalCompose;
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	};

	UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
	UTEST_NOT_NULL("Class metadata", ClassMetaData);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("IncrementalDropRedirects"));
	const FString Folder = TestContent.GetPackagePath();
	UEntityPrefab* Lorry = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), TEXT("IC_Lorry"), Folder / TEXT("IC_Lorry"));
	UTEST_NOT_NULL("IC_Lorry created", Lorry);
	verse::entity* LorryTemplate = TemplateOf(*Lorry);
	UTEST_NOT_NULL("IC_Lorry's template", LorryTemplate);
	UTEST_NOT_NULL("IC_Lorry's template has a mesh", AddMesh(3, *LorryTemplate));
	UTEST_TRUE("IC_Lorry saved", UE::EntityMetaData::Tests::Utils::SavePrefab(*Lorry));
	const FTopLevelAssetPath ClassLorry(Lorry->GeneratedClass->GetPathName());
	const FString PackageNameTruck = Folder / TEXT("IC_Truck");
	const FTopLevelAssetPath ClassTruck(FName(*PackageNameTruck), FName(TEXT("IC_Truck_C")));

	// IC_Truck's package as the rename leaves it: its asset and its class redirected to IC_Lorry's
	{
		UPackage* PackageTruck = CreatePackage(*PackageNameTruck);
		UObjectRedirector* AssetRedirector = NewObject<UObjectRedirector>(PackageTruck, FName(TEXT("IC_Truck")), RF_Public | RF_Standalone);
		AssetRedirector->DestinationObject = Lorry;
		UObjectRedirector* ClassRedirector = NewObject<UObjectRedirector>(PackageTruck, ClassTruck.GetAssetName(), RF_Public | RF_Standalone);
		ClassRedirector->DestinationObject = Lorry->GeneratedClass;
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		UTEST_TRUE("IC_Truck's package saved with the redirectors", UPackage::SavePackage(PackageTruck, nullptr, *FPackageName::LongPackageNameToFilename(PackageNameTruck, FPackageName::GetAssetPackageExtension()), SaveArgs));
	}
	ClassMetaData->InvalidatePackage(FName(*PackageNameTruck));
	const FEntityClassMetaData* ThroughRedirector = ClassMetaData->FindOrLoad(ClassTruck);
	UTEST_TRUE("IC_Truck's path leads to IC_Lorry's class through the redirector", ThroughRedirector != nullptr && ThroughRedirector->ClassPath == ClassLorry);

	TArray<FTopLevelAssetPath> Dropped;
	const FDelegateHandle Handle = ClassMetaData->OnClassesInvalidated().AddLambda([&Dropped](TConstArrayView<FTopLevelAssetPath> InClassPaths)
	{
		Dropped.Append(InClassPaths.GetData(), InClassPaths.Num());
	});
	ON_SCOPE_EXIT
	{
		ClassMetaData->OnClassesInvalidated().Remove(Handle);
	};
	{
		const uint32 RevisionBefore = UE::EntityMetaData::Generated::GetRecordReadRevision();
		const FScopedSortRemovedRedirect Redirect;
		UTEST_FALSE("The sort redirect is registered", Redirect.Redirects.IsEmpty());
		ClassMetaData->SyncComposeInputs();
		// The redirect changes what composing reads only once a generated struct of the mesh component exists: reading IC_Lorry made it
		TestNotEqual(TEXT("The sort redirect changes what IC_Lorry's mesh record reads (the record read revision moves)"), UE::EntityMetaData::Generated::GetRecordReadRevision(), RevisionBefore);
		TArray<FString> Names;
		for (const FTopLevelAssetPath& Path : Dropped)
		{
			Names.Add(Path.ToString());
		}
		AddInfo(FString::Printf(TEXT("The sync drop lists [%s]."), *FString::Join(Names, TEXT(", "))));
		TestTrue(TEXT("The sync drops IC_Lorry, composed under the inputs before the redirect"), Dropped.Contains(ClassLorry));
		TestTrue(TEXT("The drop lists IC_Truck's old path, by which an instance saved before the rename names IC_Lorry"), Dropped.Contains(ClassTruck));
	}

	// The world's compose reads IC_Truck's path again; a later change of IC_Lorry's package then lists the old path
	ThroughRedirector = ClassMetaData->FindOrLoad(ClassTruck);
	UTEST_TRUE("IC_Truck's path read again leads to IC_Lorry's class", ThroughRedirector != nullptr && ThroughRedirector->ClassPath == ClassLorry);
	Dropped.Reset();
	ClassMetaData->InvalidatePackage(ClassLorry.GetPackageName());
	TestTrue(TEXT("A change of IC_Lorry's package lists IC_Lorry"), Dropped.Contains(ClassLorry));
	TestTrue(TEXT("A change of IC_Lorry's package lists IC_Truck's old path"), Dropped.Contains(ClassTruck));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
