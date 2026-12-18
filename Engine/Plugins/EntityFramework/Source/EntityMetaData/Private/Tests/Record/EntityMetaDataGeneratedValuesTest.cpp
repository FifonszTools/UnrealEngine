// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "UObject/UE5MainStreamObjectVersion.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "Editor.h"
#include "Entity.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "Tests/EntityMetaDataKnownEngineBehaviorsTestTypes.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Record/EntityMetaDataAssetPaths.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Record/EntityMetaDataComponentLevelCodec.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Record/EntityMetaDataRecordFormatInternal.h"
#include "MetaData/Record/EntityMetaDataRecordPath.h"
#include "MetaData/Tests/EntityMetaDataSimulatedSave.h"
#include "MetaData/Write/EntityMetaDataBuildRecord.h"
#include "MetaData/Write/EntityMetaDataCaptureComponentLevel.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/PackageName.h"
#include "LevelEntity.h"
#include "MeshEntityComponent.h"
#include "SceneGraphUtil.h"
#include "Serialization/CustomVersion.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "TransformEntityComponent.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/Package.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/UObjectIterator.h"
#include "VerseString.h"

/*
 * Unit tests of the generated-struct values (EntityMetaDataComponentLevel.h): capture from live components, save as deltas,
 * resolve over the parent level, the bytes themselves, Verse colors, asset paths, and a type whose class changed shape under
 * its name read against tagged loading. The live cases build an unsaved prefab derived from a truck prefab made for the test in its own
 * folder (UE::EntityMetaData::Tests::Content::MakeTruckPrefab); nothing to check where the plugins the truck content uses are not enabled.
 */
namespace UE::EntityMetaData::Tests::GeneratedValues
{

using namespace UE::EntityMetaData::Generated;
using namespace UE::EntityMetaData::Tests::GeneratedUtils;
using namespace UE::EntityMetaData::Tests::CombinationMatrix;

static const TCHAR* const SecondMaterialClassPath = Content::Assets::SecondMaterialClassPath;
static const TCHAR* const BaseMaterialAssetPath = TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial");

static void SetBool(FName InName, bool bInValue, UObject& InOutObject)
{
	const FBoolProperty* Property = CastFieldChecked<FBoolProperty>(FindByVerseName(InOutObject.GetClass(), InName));
	EditLikeDetailsPanel({ Property }, [&]() { Property->SetPropertyValue_InContainer(&InOutObject, bInValue); }, InOutObject);
}

/** Replaces a mesh component's slot with InWrapper, the way the details panel does. */
static void ReplaceSlot(FName InSlotName, UObject* InWrapper, verse::mesh_component& InOutMesh)
{
	const FObjectProperty* Slot = CastFieldChecked<FObjectProperty>(FindByVerseName(InOutMesh.GetClass(), InSlotName));
	EditLikeDetailsPanel({ Slot }, [&]() { Slot->SetObjectPropertyValue_InContainer(&InOutMesh, InWrapper); }, InOutMesh);
}

/**
 * The scene of the live cases:
 *   - the truck prefab (MakeTruckPrefab), whose truck mesh has a material slot Tan holding a wrapper of the test material (parameters
 *     MyScalarParam and MyColorParam);
 *   - the derived prefab (GV_Prefab_<id>), which derives from the truck prefab and edits its template components:
 *     TranslucencySortPriority 7, Tan's MyScalarParam 0.25 and MyColorParam.G 0.1, translation (0, 50, 0);
 *   - a map with instances of the derived prefab, each editing something else (Edited, ClassChanged, SameClassReplaced, BaseWrapper,
 *     MaterialPathOnly).
 * Only the truck prefab is saved, in the test's folder; the derived prefab stays unsaved.
 */
struct FGeneratedScene
{
	/** The test's folder (UE::EntityMetaData::Tests::FScopedTestContentFolder), for the scene's duration. */
	TUniquePtr<UE::EntityMetaData::Tests::FScopedTestContentFolder> TestContent;
	const UEntityPrefab* BasePrefab = nullptr;
	UEntityPrefab* Prefab = nullptr;
	const UClass* SecondMaterialClass = nullptr;
	UWorld* World = nullptr;

	/** The instance that overrides TranslucencySortPriority (9), Tan's MyColorParam.R (0.8) and the translation, and hides the mesh. */
	verse::entity* Edited = nullptr;
	/** The instance that replaces Tan's wrapper by a wrapper of another material class (M_TestSecond) and sets that wrapper's Roughness (3.5). */
	verse::entity* ClassChanged = nullptr;
	/**
	 * The instance that replaces Tan's wrapper by a new wrapper of the same class as the derived prefab's and sets its MyScalarParam (0.75):
	 * a new subobject, which starts from its class's defaults.
	 */
	verse::entity* SameClassReplaced = nullptr;
	/** The instance that replaces Tan's wrapper by a base verse::material wrapper given an asset path, as C++ helpers make slot wrappers. */
	verse::entity* BaseWrapper = nullptr;
	/**
	 * The instance that replaces Tan's wrapper by a wrapper of another material class (M_TestSecond) whose AssetForEditor is empty: the
	 * class's MaterialPath is the wrapper's asset.
	 */
	verse::entity* MaterialPathOnly = nullptr;
	FString MaterialPathOnlyExpected;

	verse::entity* PrefabRoot() const
	{
		return Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject());
	}

	const verse::entity* BaseRoot() const
	{
		return Cast<verse::entity>(BasePrefab->GeneratedClass->GetDefaultObject());
	}

	/** False when there is nothing to check (an info says so) or the scene could not be made (errors say why). */
	bool Build(FAutomationTestBase& InTest)
	{
		if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(InTest))
		{
			return false;
		}
		TestContent = MakeUnique<UE::EntityMetaData::Tests::FScopedTestContentFolder>(InTest, TEXT("GeneratedValues"));
		const FString Folder = TestContent->GetPackagePath();
		BasePrefab = UE::EntityMetaData::Tests::Content::MakeTruckPrefab(InTest, Folder);
		SecondMaterialClass = FindObject<UClass>(nullptr, SecondMaterialClassPath);
		if (BasePrefab == nullptr || !InTest.TestNotNull(TEXT("The second material class (M_TestSecond, VerseContent)"), SecondMaterialClass))
		{
			return false;
		}

		// Part of prefab names, which must be Verse identifiers: the short form's "-" is not allowed
		const FString Name = FString::Printf(TEXT("GV_Prefab_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8).Replace(TEXT("-"), TEXT("_")));
		Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(BasePrefab->GeneratedClass), *Name, Folder / Name);
		if (!InTest.TestNotNull(TEXT("The derived prefab is created"), Prefab) || !InTest.TestNotNull(TEXT("The derived prefab has its generated class"), Prefab->GeneratedClass.Get()))
		{
			return false;
		}
		verse::mesh_component* PrefabMesh = FindComponent<verse::mesh_component>(*PrefabRoot());
		verse::transform_component* PrefabTransform = FindComponent<verse::transform_component>(*PrefabRoot());
		if (!InTest.TestNotNull(TEXT("Prefab mesh"), PrefabMesh) || !InTest.TestNotNull(TEXT("Prefab transform"), PrefabTransform) || !InTest.TestNotNull(TEXT("Prefab Tan"), SlotWrapper(*PrefabMesh, "Tan")))
		{
			return false;
		}
		SetInt64("TranslucencySortPriority", 7, *PrefabMesh);
		SetDouble("MyScalarParam", 0.25, *SlotWrapper(*PrefabMesh, "Tan"));
		SetStructMember("MyColorParam", "G", 0.1, *SlotWrapper(*PrefabMesh, "Tan"));
		SetLocalTranslation(FVector(0.0, 50.0, 0.0), *PrefabTransform);
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);

		World = UEditorLoadingAndSavingUtils::NewBlankMap(false);
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
		auto MakeInstance = [LevelRoot, this](const TCHAR* InstanceName)
		{
			return UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefab->GeneratedClass)).SetEntityName(InstanceName));
		};

		Edited = MakeInstance(TEXT("GV_Edited"));
		{
			verse::mesh_component& Mesh = *FindComponent<verse::mesh_component>(*Edited);
			SetInt64("TranslucencySortPriority", 9, Mesh);
			SetBool("VisibleInternal", false, Mesh);
			SetStructMember("MyColorParam", "R", 0.8, *SlotWrapper(Mesh, "Tan"));
			SetLocalTranslation(FVector(300.0, 0.0, 0.0), *FindComponent<verse::transform_component>(*Edited));
		}

		ClassChanged = MakeInstance(TEXT("GV_ClassChanged"));
		{
			verse::mesh_component& Mesh = *FindComponent<verse::mesh_component>(*ClassChanged);
			UObject* Wrapper = NewObject<UObject>(&Mesh, SecondMaterialClass, NAME_None, RF_Transactional);
			ReplaceSlot("Tan", Wrapper, Mesh);
			SetDouble("Roughness", 3.5, *Wrapper);
		}

		SameClassReplaced = MakeInstance(TEXT("GV_SameClassReplaced"));
		{
			verse::mesh_component& Mesh = *FindComponent<verse::mesh_component>(*SameClassReplaced);
			UObject* Wrapper = NewObject<UObject>(&Mesh, SlotWrapper(Mesh, "Tan")->GetClass(), NAME_None, RF_Transactional);
			ReplaceSlot("Tan", Wrapper, Mesh);
			SetDouble("MyScalarParam", 0.75, *Wrapper);
		}

		BaseWrapper = MakeInstance(TEXT("GV_BaseWrapper"));
		{
			verse::mesh_component& Mesh = *FindComponent<verse::mesh_component>(*BaseWrapper);
			verse::material* Wrapper = NewObject<verse::material>(&Mesh, NAME_None, RF_Transactional);
			ReplaceSlot("Tan", Wrapper, Mesh);
			// Edited as the details panel edits a value of a slot's wrapper: through the mesh component that shows it, which tears the
			// entity down for the edit (a direct asset path change under a live mesh's material snapshot is an engine ensure)
			const FProperty* AssetProperty = FindFProperty<FProperty>(Wrapper->GetClass(), GetAssetPathFieldName());
			const FProperty* TanProperty = FindByVerseName(Mesh.GetClass(), "Tan");
			EditLikeDetailsPanel({ TanProperty, AssetProperty }, [Wrapper]() { Wrapper->SetAssetPath(BaseMaterialAssetPath); }, Mesh);
		}

		MaterialPathOnly = MakeInstance(TEXT("GV_MaterialPathOnly"));
		{
			verse::mesh_component& Mesh = *FindComponent<verse::mesh_component>(*MaterialPathOnly);
			verse::material* Wrapper = CastChecked<verse::material>(NewObject<UObject>(&Mesh, SecondMaterialClass, NAME_None, RF_Transactional));
			Wrapper->SetAssetPath(FString());
			MaterialPathOnlyExpected = VerseStringToFString(Wrapper->MaterialPath.Get());
			ReplaceSlot("Tan", Wrapper, Mesh);
		}
		return true;
	}

	void Teardown()
	{
		if (Prefab != nullptr)
		{
			// The derived prefab is never saved: its package is left clean, so that a later save of the dirty packages does not write it
			Prefab->GetPackage()->SetDirtyFlag(false);
		}
		if (World != nullptr)
		{
			UEditorLoadingAndSavingUtils::NewBlankMap(false);
		}
	}
};

/** One component class's chain: class defaults, the truck prefab's template, the derived prefab's template (resolved from bytes at each step). */
struct FChain
{
	const UClass* Class = nullptr;
	Record::FComponentLevel Defaults;
	Record::FComponentLevel DecodedBaseLevel;
	Record::FComponentLevel DecodedPrefabLevel;
};

/**
 * Captures and saves InLive over InParentComponentLevel, resolves the bytes back over InParentComponentLevel, and checks the result against InLive (values and operations).
 * InAsLoadedLeaves: payload leaves the resolved level may hold differently from InLive, as loading changes them after the values it reads
 * (a material wrapper's asset path taken from its class's MaterialPath); OutAsLoaded gets those that do differ.
 */
static bool RoundTrip(FAutomationTestBase& InTest, const FString& InLabel, const verse::component& InLive, const Record::FComponentLevel& InParentComponentLevel, Record::FComponentLevel& OutDecodedComponentLevel, TArray<uint8>* OutHeader = nullptr, TArray<uint8>* OutPayload = nullptr, TFunction<bool(const FString&)> InAsLoadedLeaves = nullptr, TArray<FString>* OutAsLoaded = nullptr)
{
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save(&InLive);
	Record::FComponentLevel Level;
	if (!InTest.TestTrue(*(InLabel + TEXT(": captured")), Write::CaptureComponentLevel(Save.GetContext(), InLive, Level)))
	{
		return false;
	}
	// The classes of the objects InLive's package saves, what reading the saved level needs
	FEntityMetaDataExportClasses ExportClasses;
	Record::CollectLiveExportClasses(Save.GetContext(), InLive, ExportClasses);
	TArray<uint8> Header;
	TArray<uint8> Payload;
	FTestRecordTables RecordTables;
	if (!InTest.TestTrue(*(InLabel + TEXT(": saved")), UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*InLive.GetClass(), InParentComponentLevel, Level, RecordTables.Tables, Header, Payload)))
	{
		return false;
	}
	if (!InTest.TestTrue(*(InLabel + TEXT(": resolved")), DecodeComponentLevel(*InLive.GetClass(), Header, Payload, InParentComponentLevel, ExportClasses, InLive.GetFName(), Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, OutDecodedComponentLevel)))
	{
		return false;
	}
	UE_LOGF(LogTemp, Display, "[GeneratedValues] %ls: header {%ls} payload {%ls}\n  header ops %ls\n  payload ops %ls\n  bytes: header %d, payload %d", *InLabel, *Dump(OutDecodedComponentLevel.Header), *Dump(OutDecodedComponentLevel.Payload), *OutDecodedComponentLevel.HeaderOverrides.ToDebugString(), *OutDecodedComponentLevel.PayloadOverrides.ToDebugString(), Header.Num(), Payload.Num());
	InTest.TestEqual(*(InLabel + TEXT(": resolved header values match the live component")), FString::Join(DifferingLeaves(OutDecodedComponentLevel.Header, Level.Header), TEXT(", ")), FString());
	TArray<FString> Differing = DifferingLeaves(OutDecodedComponentLevel.Payload, Level.Payload);
	if (InAsLoadedLeaves)
	{
		for (const FString& Leaf : Differing)
		{
			if (InAsLoadedLeaves(Leaf) && OutAsLoaded != nullptr)
			{
				OutAsLoaded->Add(Leaf);
			}
		}
		Differing.RemoveAll([&InAsLoadedLeaves](const FString& Leaf) { return InAsLoadedLeaves(Leaf); });
	}
	InTest.TestEqual(*(InLabel + TEXT(": resolved payload values match the live component")), FString::Join(Differing, TEXT(", ")), FString());
	InTest.TestTrue(*(InLabel + TEXT(": resolved header operations match the live component")), AreOperationsEqual(OutDecodedComponentLevel.HeaderOverrides, Level.HeaderOverrides));
	if (!InTest.TestTrue(*(InLabel + TEXT(": resolved payload operations match the live component")), AreOperationsEqual(OutDecodedComponentLevel.PayloadOverrides, Level.PayloadOverrides)))
	{
		InTest.AddInfo(FString::Printf(TEXT("captured ops %s"), *Level.PayloadOverrides.ToDebugString()));
	}
	if (OutHeader != nullptr)
	{
		*OutHeader = MoveTemp(Header);
	}
	if (OutPayload != nullptr)
	{
		*OutPayload = MoveTemp(Payload);
	}
	return true;
}

static bool BuildChain(FAutomationTestBase& InTest, const FGeneratedScene& InScene, bool bInMesh, FChain& Out)
{
	auto GetComponent = [bInMesh](const verse::entity& Entity) -> const verse::component*
	{
		return bInMesh ? static_cast<const verse::component*>(FindComponent<verse::mesh_component>(Entity)) : static_cast<const verse::component*>(FindComponent<verse::transform_component>(Entity));
	};
	const verse::component* Base = GetComponent(*InScene.BaseRoot());
	Out.Class = Base->GetClass();
	if (!InTest.TestTrue(TEXT("Defaults level"), Record::MakeDefaultsLevel(*Out.Class, Out.Defaults)))
	{
		return false;
	}
	const FString Kind = bInMesh ? TEXT("mesh") : TEXT("transform");
	return RoundTrip(InTest, Kind + TEXT(" truck prefab"), *Base, Out.Defaults, Out.DecodedBaseLevel) && RoundTrip(InTest, Kind + TEXT(" prefab"), *GetComponent(*InScene.PrefabRoot()), Out.DecodedBaseLevel, Out.DecodedPrefabLevel);
}

static FName TanName()
{
	return FName(TEXT("Tan"));
}

/** The UE name of the mesh slot whose Verse name is InSlotVerseName (the slot's subobject property path in a header). */
static FEntityMetaDataRecordPath SlotPath(const Record::FComponentLevel& InComponentLevel, FName InSlotVerseName)
{
	const FEntityMetaDataComponentHeader* Header = InComponentLevel.Header.GetPtrOrNull();
	if (Header != nullptr)
	{
		for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : Header->SubObjects)
		{
			if (Pair.Key.Num() == 1 && !Pair.Key[0].IsElement() && ::Verse::Names::UEPropToVerseFName(Pair.Key[0].Field) == InSlotVerseName)
			{
				return Pair.Key;
			}
		}
	}
	return FEntityMetaDataRecordPath();
}

/** The class the header names for the slot, as a path; "<none>" when it names none. */
static FString HeaderTag(const Record::FComponentLevel& InComponentLevel, FName InSlotVerseName)
{
	const FEntityMetaDataComponentHeader* Header = InComponentLevel.Header.GetPtrOrNull();
	const FSoftClassPath* Class = Header != nullptr ? Header->FindSubObjectClassPath(SlotPath(InComponentLevel, InSlotVerseName)) : nullptr;
	return Class != nullptr ? Class->ToString() : TEXT("<none>");
}

/** The operation the level's header delta holds on the slot's entry. */
static EOverriddenPropertyOperation HeaderEntryOperation(const Record::FComponentLevel& InComponentLevel, FName InSlotVerseName)
{
	const FMapProperty* Map = CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentHeader, SubObjects)));
	const FOverriddenPropertyNode* MapNode = InComponentLevel.HeaderOverrides.GetRootOverriddenPropertyNode().FindNode(FOverriddenPropertyNodeID(Map));
	const FEntityMetaDataRecordPath Path = SlotPath(InComponentLevel, InSlotVerseName);
	const FOverriddenPropertyNode* Node = MapNode != nullptr ? MapNode->FindNode(FOverriddenPropertyNodeID::FromMapKey(Map->KeyProp, &Path)) : nullptr;
	return Node != nullptr ? Node->GetOperation() : EOverriddenPropertyOperation::None;
}

/**
 * Whether InCopy is an exact copy of InSource: the same operation, and the same sub nodes in the same order, each with the same node ID and
 * recursively the same tree. Unlike AreNodesEqual, an empty leaf counts. Each difference is described in OutDifferences, by node path.
 */
static void CompareOperationTrees(const FOverriddenPropertyNode& InSource, const FOverriddenPropertyNode& InCopy, const FString& InPath, TArray<FString>& OutDifferences)
{
	if (InSource.GetOperation() != InCopy.GetOperation())
	{
		OutDifferences.Add(FString::Printf(TEXT("%s: operation %d, copied as %d"), *InPath, int32(InSource.GetOperation()), int32(InCopy.GetOperation())));
	}
	const TArray<FOverriddenPropertyNode>& SourceSubNodes = InSource.GetSubPropertyNodes();
	const TArray<FOverriddenPropertyNode>& CopySubNodes = InCopy.GetSubPropertyNodes();
	if (SourceSubNodes.Num() != CopySubNodes.Num())
	{
		OutDifferences.Add(FString::Printf(TEXT("%s: %d sub nodes, copied as %d"), *InPath, SourceSubNodes.Num(), CopySubNodes.Num()));
	}
	for (int32 Index = 0; Index < FMath::Min(SourceSubNodes.Num(), CopySubNodes.Num()); ++Index)
	{
		const FOverriddenPropertyNode& SourceSubNode = SourceSubNodes[Index];
		const FOverriddenPropertyNode& CopySubNode = CopySubNodes[Index];
		const FString SubPath = InPath + TEXT("/") + SourceSubNode.GetNodeID().ToDebugString();
		if (!(SourceSubNode.GetNodeID() == CopySubNode.GetNodeID()))
		{
			OutDifferences.Add(FString::Printf(TEXT("%s: sub node %d copied as %s"), *SubPath, Index, *CopySubNode.GetNodeID().ToDebugString()));
			continue;
		}
		CompareOperationTrees(SourceSubNode, CopySubNode, SubPath, OutDifferences);
	}
}

} // namespace UE::EntityMetaData::Tests::GeneratedValues

/**
 * Capture, save and resolve through a four-level chain (class defaults, the truck prefab, the derived prefab, an instance of the derived
 * prefab; see FGeneratedScene), each level resolved from its bytes over the resolved parent level; every resolved level must equal its
 * live capture (values and operations). Also: the nearest level wins; struct members are overridden member by member; a slot whose class
 * changed starts from the new class's default object, without the parent's overrides of the old one; natively serialized structs are
 * overridden whole.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesChainTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Generated.Values.Chain", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesChainTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	FGeneratedScene Scene;
	ON_SCOPE_EXIT { Scene.Teardown(); };
	if (!Scene.Build(*this))
	{
		return true;
	}

	FChain Mesh;
	FChain Transform;
	if (!BuildChain(*this, Scene, true, Mesh) || !BuildChain(*this, Scene, false, Transform))
	{
		return false;
	}

	// The instance Edited: the instance's own values win (sort priority 9, R 0.8), the derived prefab's show through where the instance did
	// not override (G 0.1, MyScalarParam 0.25)
	UE::EntityMetaData::Record::FComponentLevel Edited;
	if (RoundTrip(*this, TEXT("mesh edited"), *FindComponent<verse::mesh_component>(*Scene.Edited), Mesh.DecodedPrefabLevel, Edited))
	{
		const int64* Sort = FindValueByVersePath<int64, FInt64Property>(Edited.Payload, { "TranslucencySortPriority" });
		TestTrue(TEXT("Nearest level wins: the instance's TranslucencySortPriority"), Sort != nullptr && *Sort == 9);
		const bool* Visible = FindValueByVersePath<bool, FBoolProperty>(Edited.Payload, { "VisibleInternal" });
		TestTrue(TEXT("The instance's visibility"), Visible != nullptr && !*Visible);
		const double* R = FindValueByVersePath<double, FDoubleProperty>(Edited.Payload, { TanName(), "MyColorParam", "R" });
		const double* G = FindValueByVersePath<double, FDoubleProperty>(Edited.Payload, { TanName(), "MyColorParam", "G" });
		const double* Scalar = FindValueByVersePath<double, FDoubleProperty>(Edited.Payload, { TanName(), "MyScalarParam" });
		TestTrue(TEXT("Struct member: the instance's R"), R != nullptr && *R == 0.8);
		TestTrue(TEXT("Struct member: P's G shows through"), G != nullptr && *G == 0.1);
		TestTrue(TEXT("P's scalar shows through"), Scalar != nullptr && *Scalar == 0.25);
		TestEqual(TEXT("Struct member: Tan.MyColorParam is Modified"), GetOperationByVersePath(Edited.PayloadOverrides, Edited.Payload.GetScriptStruct(), { TanName(), "MyColorParam" }), EOverriddenPropertyOperation::Modified);
		TestEqual(TEXT("Struct member: G has no operation at the instance"), GetOperationByVersePath(Edited.PayloadOverrides, Edited.Payload.GetScriptStruct(), { TanName(), "MyColorParam", "G" }), EOverriddenPropertyOperation::None);
	}

	// Class change (the instance ClassChanged): the new class's defaults, the level's own Roughness, nothing from the derived prefab's Tan
	UE::EntityMetaData::Record::FComponentLevel ClassChanged;
	if (RoundTrip(*this, TEXT("mesh class changed"), *FindComponent<verse::mesh_component>(*Scene.ClassChanged), Mesh.DecodedPrefabLevel, ClassChanged))
	{
		TestEqual(TEXT("Class change: the header names the new class"), HeaderTag(ClassChanged, TanName()), Scene.SecondMaterialClass->GetPathName());
		TestEqual(TEXT("Class change: the slot's entry is Add in the header (the level set the reference)"), HeaderEntryOperation(ClassChanged, TanName()), EOverriddenPropertyOperation::Add);
		const double* Roughness = FindValueByVersePath<double, FDoubleProperty>(ClassChanged.Payload, { TanName(), "Roughness" });
		TestTrue(TEXT("Class change: the level's Roughness"), Roughness != nullptr && *Roughness == 3.5);
		TestNull(TEXT("Class change: the old class's parameters are gone"), FindValueByVersePath<double, FDoubleProperty>(ClassChanged.Payload, { TanName(), "MyScalarParam" }));
		const int64* Sort = FindValueByVersePath<int64, FInt64Property>(ClassChanged.Payload, { "TranslucencySortPriority" });
		TestTrue(TEXT("Nearest level wins: P's TranslucencySortPriority where the instance did not override it"), Sort != nullptr && *Sort == 7);

		// Every other parameter of the new class is the new class's default object's
		// The new wrapper has no archetype in the derived prefab (the wrapper's name is its own): the wrapper starts from its class's default object
		FInstancedStruct FromDefaults;
		TArray<FEntityMetaDataRecordPath> NewSubObjects;
		if (TestTrue(TEXT("Class change: payload converted from the class defaults"), UE::EntityMetaData::Record::ConvertPayload(*Mesh.Class, Mesh.DecodedPrefabLevel.Header.GetPtrOrNull(), Mesh.DecodedPrefabLevel.Payload, ClassChanged.Header.GetPtrOrNull(), FromDefaults, &NewSubObjects)))
		{
			TArray<FString> Differing = DifferingLeaves(FromDefaults, ClassChanged.Payload);
			Differing.RemoveAll([](const FString& Path) { return !Path.StartsWith(TEXT("Tan.")); });
			TestEqual(TEXT("Class change: only Roughness differs from the new class's defaults"), FString::Join(Differing, TEXT(", ")), FString(TEXT("Tan.Roughness")));
			TestEqual(TEXT("Class change: the slot is a new subobject"), FString::JoinBy(NewSubObjects, TEXT(", "), [](const FEntityMetaDataRecordPath& Path) { return Path.Num() == 1 ? ::Verse::Names::UEPropToVerseFName(Path[0].Field).ToString() : Path.ToString(); }), FString(TEXT("Tan")));
		}
	}

	// Same class, new subobject (the instance SameClassReplaced): the class's defaults and the level's scalar, nothing from the derived prefab's Tan
	UE::EntityMetaData::Record::FComponentLevel SameClass;
	if (RoundTrip(*this, TEXT("mesh same class replaced"), *FindComponent<verse::mesh_component>(*Scene.SameClassReplaced), Mesh.DecodedPrefabLevel, SameClass))
	{
		TestEqual(TEXT("Same class: the slot's entry is Add in the header (the level set the reference)"), HeaderEntryOperation(SameClass, TanName()), EOverriddenPropertyOperation::Add);
		const UObject* Wrapper = SlotWrapper(*FindComponent<verse::mesh_component>(*Scene.SameClassReplaced), "Tan");
		const double* G = FindValueByVersePath<double, FDoubleProperty>(SameClass.Payload, { TanName(), "MyColorParam", "G" });
		const double DefaultG = GetStructMemberValue(*Wrapper->GetClass()->GetDefaultObject(), "MyColorParam", "G");
		TestTrue(TEXT("Same class: G is the class default's, not P's"), G != nullptr && *G == DefaultG && DefaultG != 0.1);
		const double* Scalar = FindValueByVersePath<double, FDoubleProperty>(SameClass.Payload, { TanName(), "MyScalarParam" });
		TestTrue(TEXT("Same class: the level's scalar"), Scalar != nullptr && *Scalar == 0.75);
	}

	// Transform: natively serialized structs are overridden whole
	UE::EntityMetaData::Record::FComponentLevel EditedTransform;
	if (RoundTrip(*this, TEXT("transform edited"), *FindComponent<verse::transform_component>(*Scene.Edited), Transform.DecodedPrefabLevel, EditedTransform))
	{
		TArray<FString> NativeSubNodes;
		FindNativeStructSubNodes(EditedTransform.PayloadOverrides.GetRootOverriddenPropertyNode(), *EditedTransform.Payload.GetScriptStruct(), FString(), NativeSubNodes);
		TestEqual(TEXT("No natively serialized struct is overridden member by member"), FString::Join(NativeSubNodes, TEXT(", ")), FString());
		TestEqual(TEXT("The instance's translation"), FindComponent<verse::transform_component>(*Scene.Edited)->GetLocalFTransform().GetTranslation(), FVector(300.0, 0.0, 0.0));
		TestTrue(TEXT("The local transform is overridden at the instance"), GetOperationByVersePath(EditedTransform.PayloadOverrides, EditedTransform.Payload.GetScriptStruct(), { verse::transform_component::GetLocalTransformVerseName() }) != EOverriddenPropertyOperation::None);
	}
	UE::EntityMetaData::Record::FComponentLevel UntouchedTransform;
	if (RoundTrip(*this, TEXT("transform untouched"), *FindComponent<verse::transform_component>(*Scene.ClassChanged), Transform.DecodedPrefabLevel, UntouchedTransform))
	{
		TestEqual(TEXT("An untouched transform resolves to P's"), FString::Join(DifferingLeaves(UntouchedTransform.Payload, Transform.DecodedPrefabLevel.Payload), TEXT(", ")), FString());
	}
	return true;
}

/**
 * The asset path of a slot: a base verse::material wrapper given a path (many slots then share one class tag, so only the path says
 * which material they use), and a generated wrapper whose AssetForEditor was emptied from code: no override is recorded, so its package
 * does not save the empty path and the record does not write it; resolving gives the class default object's path, which loading gives too
 * (the archetype's AssetForEditor). The fallback to the class's MaterialPath for a wrapper saved with no path is checked against loading
 * by Parity.GeneratedValuesAgainstLoading (GVL_MaterialPathOnly).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesAssetPathTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Generated.Values.AssetPaths", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesAssetPathTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// Levels captured outside a save: the tests' simulated save says what is saved
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save;
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	FGeneratedScene Scene;
	ON_SCOPE_EXIT { Scene.Teardown(); };
	if (!Scene.Build(*this))
	{
		return true;
	}
	FChain Mesh;
	if (!BuildChain(*this, Scene, true, Mesh))
	{
		return false;
	}

	const FSoftObjectPtr* PrefabPath = FindValueByVersePath<FSoftObjectPtr, FSoftObjectProperty>(Mesh.DecodedPrefabLevel.Payload, { TanName(), GetAssetPathFieldName() });
	const UObject* PrefabTan = SlotWrapper(*FindComponent<verse::mesh_component>(*Scene.PrefabRoot()), "Tan");
	TestTrue(TEXT("P's Tan holds its effective asset path"), PrefabPath != nullptr && PrefabPath->ToString() == UE::EntityMetaData::Record::GetEffectiveAssetPath(PrefabTan).ToString() && !PrefabPath->IsNull());

	UE::EntityMetaData::Record::FComponentLevel BaseWrapper;
	if (RoundTrip(*this, TEXT("mesh base wrapper"), *FindComponent<verse::mesh_component>(*Scene.BaseWrapper), Mesh.DecodedPrefabLevel, BaseWrapper))
	{
		TestEqual(TEXT("Base wrapper: the header names verse::material"), HeaderTag(BaseWrapper, TanName()), verse::material::StaticClass()->GetPathName());
		const FSoftObjectPtr* Path = FindValueByVersePath<FSoftObjectPtr, FSoftObjectProperty>(BaseWrapper.Payload, { TanName(), GetAssetPathFieldName() });
		TestTrue(TEXT("Base wrapper: the payload holds the assigned asset path"), Path != nullptr && Path->ToString() == BaseMaterialAssetPath);
		TestEqual(TEXT("Base wrapper: the asset path is Replace"), GetOperationByVersePath(BaseWrapper.PayloadOverrides, BaseWrapper.Payload.GetScriptStruct(), { TanName(), GetAssetPathFieldName() }), EOverriddenPropertyOperation::Replace);
	}

	UTEST_FALSE("The second material class has a MaterialPath", Scene.MaterialPathOnlyExpected.IsEmpty());
	UE::EntityMetaData::Record::FComponentLevel MaterialPathOnly;
	TArray<FString> AsLoaded;
	auto IsAssetPathLeaf = [](const FString& Leaf) { return Leaf.EndsWith(FString(TEXT(".")) + GetAssetPathFieldName().ToString()); };
	if (RoundTrip(*this, TEXT("mesh material path only"), *FindComponent<verse::mesh_component>(*Scene.MaterialPathOnly), Mesh.DecodedPrefabLevel, MaterialPathOnly, nullptr, nullptr, IsAssetPathLeaf, &AsLoaded))
	{
		const UObject* Wrapper = SlotWrapper(*FindComponent<verse::mesh_component>(*Scene.MaterialPathOnly), "Tan");
		TestTrue(TEXT("MaterialPath only: AssetForEditor is empty"), Wrapper != nullptr && UE::EntityMetaData::Tests::Utils::GetWrapperAssetPath(*CastChecked<UVerseAssetPtr>(Wrapper)).IsNull());
		const FSoftObjectPtr* Path = FindValueByVersePath<FSoftObjectPtr, FSoftObjectProperty>(MaterialPathOnly.Payload, { TanName(), GetAssetPathFieldName() });
		TestTrue(TEXT("MaterialPath only: the resolved payload holds the class's path"), Path != nullptr && Path->ToString() == Scene.MaterialPathOnlyExpected);
		TestEqual(TEXT("MaterialPath only: only the asset path differs from the live wrapper, which holds none until loaded"), AsLoaded.Num(), 1);
	}
	UE::EntityMetaData::Record::FComponentLevel Captured;
	if (TestTrue(TEXT("MaterialPath only: captured"), UE::EntityMetaData::Write::CaptureComponentLevel(Save.GetContext(), *FindComponent<verse::mesh_component>(*Scene.MaterialPathOnly), Captured)))
	{
		const FSoftObjectPtr* Saved = FindValueByVersePath<FSoftObjectPtr, FSoftObjectProperty>(Captured.Payload, { TanName(), GetAssetPathFieldName() });
		TestTrue(TEXT("MaterialPath only: the capture holds the live empty path, not a path the package does not save"), Saved != nullptr && Saved->IsNull());
	}
	return true;
}

/**
 * Verse colors through the generated values: the color struct is not natively serialized, so a member override stays
 * per member (the bytes hold the one member, the derived prefab's other members show through); an override of the whole color is
 * recorded on the color itself (the operation is logged) and resolves to the live value.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesColorTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Generated.Values.VerseColorMemberVsWhole", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesColorTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	FGeneratedScene Scene;
	ON_SCOPE_EXIT { Scene.Teardown(); };
	if (!Scene.Build(*this))
	{
		return true;
	}
	FChain Mesh;
	if (!BuildChain(*this, Scene, true, Mesh))
	{
		return false;
	}

	const UObject* Tan = SlotWrapper(*FindComponent<verse::mesh_component>(*Scene.PrefabRoot()), "Tan");
	const FStructProperty* ColorProperty = CastFieldChecked<FStructProperty>(FindByVerseName(Tan->GetClass(), "MyColorParam"));
	TestFalse(TEXT("The Verse color struct is not natively serialized"), ColorProperty->Struct->UseNativeSerialization());

	// Member: the instance Scene.Edited overrides R only
	UE::EntityMetaData::Record::FComponentLevel Member;
	if (RoundTrip(*this, TEXT("color member"), *FindComponent<verse::mesh_component>(*Scene.Edited), Mesh.DecodedPrefabLevel, Member))
	{
		const FOverriddenPropertyNode* Color = FindNodeByVersePath(Member.PayloadOverrides, Member.Payload.GetScriptStruct(), { TanName(), "MyColorParam" });
		TestTrue(TEXT("Member: the color node is Modified with one member"), Color != nullptr && Color->GetOperation() == EOverriddenPropertyOperation::Modified && Color->GetSubPropertyNodes().Num() == 1);
		TestTrue(TEXT("Member: R is overridden"), GetOperationByVersePath(Member.PayloadOverrides, Member.Payload.GetScriptStruct(), { TanName(), "MyColorParam", "R" }) != EOverriddenPropertyOperation::None);
	}

	// Whole: a new instance GV_WholeColor of the derived prefab overrides the color as one value
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(Scene.World->PersistentLevel)->GetLevelEntity();
	verse::entity* Whole = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Scene.Prefab->GeneratedClass)).SetEntityName(TEXT("GV_WholeColor")));
	UObject& WholeTan = *SlotWrapper(*FindComponent<verse::mesh_component>(*Whole), "Tan");
	const FDoubleProperty* B = CastFieldChecked<FDoubleProperty>(FindByVerseName(ColorProperty->Struct, "B"));
	EditLikeDetailsPanel({ ColorProperty }, [&]() { B->SetPropertyValue_InContainer(ColorProperty->ContainerPtrToValuePtr<void>(&WholeTan), 0.33); }, WholeTan);
	UE::EntityMetaData::Record::FComponentLevel WholeLevel;
	if (RoundTrip(*this, TEXT("color whole"), *FindComponent<verse::mesh_component>(*Whole), Mesh.DecodedPrefabLevel, WholeLevel))
	{
		const FOverriddenPropertyNode* Color = FindNodeByVersePath(WholeLevel.PayloadOverrides, WholeLevel.Payload.GetScriptStruct(), { TanName(), "MyColorParam" });
		AddInfo(FString::Printf(TEXT("Whole color edit: operation %d, %d sub nodes"), Color != nullptr ? int32(Color->GetOperation()) : -1, Color != nullptr ? Color->GetSubPropertyNodes().Num() : -1));
		TestTrue(TEXT("Whole: the color is overridden"), Color != nullptr && Color->GetOperation() != EOverriddenPropertyOperation::None);
		// The color is overridden as one value: every member is recorded with it (or the whole struct replaced), not only the member edited
		for (const TCHAR* Channel : { TEXT("R"), TEXT("G"), TEXT("B") })
		{
			TestTrue(FString::Printf(TEXT("Whole: %s is recorded with the color, not only the member edited"), Channel), Color != nullptr && (Color->GetOperation() == EOverriddenPropertyOperation::Replace || GetOperationByVersePath(WholeLevel.PayloadOverrides, WholeLevel.Payload.GetScriptStruct(), { TanName(), "MyColorParam", FName(Channel) }) != EOverriddenPropertyOperation::None));
		}
		const double* G = FindValueByVersePath<double, FDoubleProperty>(WholeLevel.Payload, { TanName(), "MyColorParam", "G" });
		const double* LiveG = &CastFieldChecked<FDoubleProperty>(FindByVerseName(ColorProperty->Struct, "G"))->GetPropertyValue_InContainer(ColorProperty->ContainerPtrToValuePtr<void>(&WholeTan));
		TestTrue(TEXT("Whole: G resolves to the live value"), G != nullptr && *G == *LiveG);
	}
	return true;
}

/**
 * The bytes: names are stored as strings (no in-memory name indices), the bytes lead with the versions they were written with, and a
 * fresh reader reads the bytes back to the same values and operations.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesBytesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.BytesRoundTrip", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesBytesTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	static const FName NameField(TEXT("GV_NameField"));
	static const FName DoubleField(TEXT("GV_DoubleField"));
	static const FName Untouched(TEXT("GV_Untouched"));
	const UScriptStruct* Type = MakeGeneratedStruct(MakeGeneratedStructName(TEXT("Test"), TEXT("BytesRoundTrip")), [](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		OutFields.Add(new FNameProperty(&InOwner, NameField));
		OutFields.Add(new FDoubleProperty(&InOwner, DoubleField));
		OutFields.Add(new FDoubleProperty(&InOwner, Untouched));
	});

	FInstancedStruct Parent(Type);
	FInstancedStruct Data(Type);
	CastFieldChecked<FNameProperty>(Type->FindPropertyByName(NameField))->SetPropertyValue_InContainer(Data.GetMutableMemory(), FName(TEXT("GV_NameValue")));
	CastFieldChecked<FDoubleProperty>(Type->FindPropertyByName(DoubleField))->SetPropertyValue_InContainer(Data.GetMutableMemory(), 2.5);
	CastFieldChecked<FDoubleProperty>(Type->FindPropertyByName(Untouched))->SetPropertyValue_InContainer(Data.GetMutableMemory(), 7.0);
	FOverriddenPropertySet Overrides;
	Overrides.GetRootOverriddenPropertyNode().SetOperation(EOverriddenPropertyOperation::Modified);
	Overrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Replace, Overrides.GetRootOverriddenPropertyNode(), FOverriddenPropertyNodeID(Type->FindPropertyByName(NameField)));
	Overrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Replace, Overrides.GetRootOverriddenPropertyNode(), FOverriddenPropertyNodeID(Type->FindPropertyByName(DoubleField)));

	TArray<uint8> Bytes;
	FTestRecordTables RecordTables;
	if (!TestTrue(TEXT("Written"), EncodeStructDelta(*Type, Data.GetMutableMemory(), Parent.GetMemory(), Overrides, RecordTables.Tables, Bytes)))
	{
		return false;
	}
	AddInfo(FString::Printf(TEXT("%d bytes"), Bytes.Num()));
	TestTrue(TEXT("The property name is stored in the record's names"), RecordTables.NameTable.Contains(NameField) && !BytesContainAnsi(Bytes, NameField.ToString()));
	TestTrue(TEXT("A name value is stored in the record's names"), RecordTables.NameTable.Contains(FName(TEXT("GV_NameValue"))) && !BytesContainAnsi(Bytes, TEXT("GV_NameValue")));
	TestFalse(TEXT("A property without an operation is not written"), RecordTables.NameTable.Contains(Untouched) || BytesContainAnsi(Bytes, Untouched.ToString()));

	// The leading versions
	{
		FMemoryReaderView Reader(MakeMemoryView(Bytes.GetData(), Bytes.Num()));
		UE::EntityMetaData::Record::FStructDeltaHeader Header;
		UE::EntityMetaData::Record::SerializeStructDeltaHeader(Reader, Header);
		TestFalse(TEXT("The versions header reads"), Reader.IsError());
		TestEqual(TEXT("Package file version recorded"), Header.FileVersionUE5, GPackageFileUEVersion.FileVersionUE5);
		TestEqual(TEXT("Licensee version recorded"), Header.LicenseeVersion, int32(GPackageFileLicenseeUEVersion));
		TestEqual(TEXT("The versions header size"), UE::EntityMetaData::Tests::GeneratedUtils::GetStructDeltaHeaderSize(Bytes), int32(Reader.Tell()));
	}

	// Bytes an older engine cannot read are refused with the reason (the caller, which knows the record, logs it), as loading refuses such
	// a package: the same bytes with their versions header changed to a newer licensee version, to a registered custom version one past this engine's, and to a custom version no engine
	// registered
	{
		const int32 HeaderSize = UE::EntityMetaData::Tests::GeneratedUtils::GetStructDeltaHeaderSize(Bytes);
		const auto WithHeader = [&Bytes, HeaderSize](TFunctionRef<void(UE::EntityMetaData::Record::FStructDeltaHeader&)> InChange)
		{
			FMemoryReaderView Reader(MakeMemoryView(Bytes.GetData(), Bytes.Num()));
			UE::EntityMetaData::Record::FStructDeltaHeader Header;
			UE::EntityMetaData::Record::SerializeStructDeltaHeader(Reader, Header);
			InChange(Header);
			TArray<uint8> Changed;
			FMemoryWriter Writer(Changed);
			UE::EntityMetaData::Record::SerializeStructDeltaHeader(Writer, Header);
			Writer.Serialize(const_cast<uint8*>(Bytes.GetData()) + HeaderSize, Bytes.Num() - HeaderSize);
			return Changed;
		};
		const auto IsRefused = [this, Type, &RecordTables](const TCHAR* InLabel, const TArray<uint8>& InBytes, const TCHAR* InReason)
		{
			FInstancedStruct Refused(Type);
			FOverriddenPropertySet RefusedOverrides;
			FString Error;
			TestFalse(InLabel, DecodeStructDelta(*Type, nullptr, InBytes, RecordTables.Tables, Refused.GetMutableMemory(), RefusedOverrides, &Error));
			TestTrue(*FString::Printf(TEXT("%s: the reason ('%s')"), InLabel, *Error), Error.Contains(InReason));
		};
		IsRefused(TEXT("A newer licensee version is refused"), WithHeader([](UE::EntityMetaData::Record::FStructDeltaHeader& Header) { Header.LicenseeVersion = int32(GPackageFileLicenseeUEVersion) + 1; }), TEXT("bytes are written with a newer licensee version"));
		IsRefused(TEXT("A newer custom version is refused"), WithHeader([](UE::EntityMetaData::Record::FStructDeltaHeader& Header) { Header.CustomVersions.SetVersion(FUE5MainStreamObjectVersion::GUID, FUE5MainStreamObjectVersion::LatestVersion + 1, TEXT("UE5MainStreamObjectVersion")); }), TEXT("newer than this engine's"));
		const FGuid UnknownKey(0x5D6C1E2Au, 0x0B3F4A71u, 0x9C2E8D45u, 0x7A1B3C6Fu);
		IsRefused(TEXT("An unknown custom version is refused"), WithHeader([&UnknownKey](UE::EntityMetaData::Record::FStructDeltaHeader& Header) { Header.CustomVersions.SetVersion(UnknownKey, 1, TEXT("EntityMetaDataTestUnknownVersion")); }), TEXT("unknown to this engine"));
	}

	// A fresh reader, over a parent with other values
	FInstancedStruct OtherParent(Type);
	CastFieldChecked<FDoubleProperty>(Type->FindPropertyByName(Untouched))->SetPropertyValue_InContainer(OtherParent.GetMutableMemory(), 11.0);
	FInstancedStruct Loaded(Type);
	FOverriddenPropertySet LoadedOverrides;
	if (TestTrue(TEXT("Read"), DecodeStructDelta(*Type, OtherParent.GetMemory(), Bytes, RecordTables.Tables, Loaded.GetMutableMemory(), LoadedOverrides)))
	{
		TestEqual(TEXT("The name value reads back"), CastFieldChecked<FNameProperty>(Type->FindPropertyByName(NameField))->GetPropertyValue_InContainer(Loaded.GetMemory()), FName(TEXT("GV_NameValue")));
		TestEqual(TEXT("The double reads back"), CastFieldChecked<FDoubleProperty>(Type->FindPropertyByName(DoubleField))->GetPropertyValue_InContainer(Loaded.GetMemory()), 2.5);
		TestEqual(TEXT("A field the bytes do not hold keeps the parent's value"), CastFieldChecked<FDoubleProperty>(Type->FindPropertyByName(Untouched))->GetPropertyValue_InContainer(Loaded.GetMemory()), 11.0);
		TestTrue(TEXT("Operations read back"), AreOperationsEqual(LoadedOverrides, Overrides));
	}
	return true;
}

/**
 * CopyOperationTree, which the capture uses to give a generated field the operations of the property it is copied from: the copy is the
 * source tree node by node, for every shape a property's operations take -- nested structs, a map's keys (added, removed, and modified
 * with their value's sub nodes), an array or a set overridden whole, an empty leaf -- into a set without an owner, the capture's case, and
 * into an owned set, with object IDs (instanced subobjects in an array of objects). An object ID is copied into a set without an owner
 * too: the capture never meets one, and the copy does not read a node ID's object. A copy of the top node alone fails the test.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesCopyOperationTreeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.CopyOperationTree", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesCopyOperationTreeTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	// The copy reads node IDs and operations only, so the fields only have to give distinct property IDs; the map keys are IDs made the
	// way overridable serialization makes them (FromMapKey: the key exported as text)
	static const FName StructField(TEXT("CT_Struct"));
	static const FName InnerField(TEXT("CT_Inner"));
	static const FName LeafX(TEXT("CT_X"));
	static const FName LeafY(TEXT("CT_Y"));
	static const FName MapField(TEXT("CT_Map"));
	static const FName MapValueField(TEXT("CT_MapValue"));
	static const FName ArrayField(TEXT("CT_Array"));
	static const FName SetField(TEXT("CT_Set"));
	static const FName ObjectArrayField(TEXT("CT_ObjectArray"));
	static const FName EmptyLeafField(TEXT("CT_EmptyLeaf"));
	static const FName MapKeyField(TEXT("CT_MapKey"));
	static const FName CopiedField(TEXT("CT_Copied"));
	const UScriptStruct* Type = MakeGeneratedStruct(MakeGeneratedStructName(TEXT("Test"), TEXT("CopyOperationTree")), [](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		for (const FName Name : { StructField, InnerField, LeafX, LeafY, MapField, MapValueField, ArrayField, SetField, ObjectArrayField, EmptyLeafField, CopiedField })
		{
			OutFields.Add(new FDoubleProperty(&InOwner, Name));
		}
		OutFields.Add(new FIntProperty(&InOwner, MapKeyField));
	});
	auto ID = [Type](FName Field)
	{
		return FOverriddenPropertyNodeID(Type->FindPropertyByName(Field));
	};
	auto KeyID = [Type](int32 Key)
	{
		return FOverriddenPropertyNodeID::FromMapKey(Type->FindPropertyByName(MapKeyField), &Key);
	};
	// An array of instanced subobjects records its elements by object ID; the copy never dereferences the object
	const FOverriddenPropertyNodeID ObjectID(GetTransientPackage());

	FOverriddenPropertySet Source;
	FOverriddenPropertyNode& Root = Source.GetRootOverriddenPropertyNode();
	Root.SetOperation(EOverriddenPropertyOperation::Modified);
	FOverriddenPropertyNode* Struct = Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, Root, ID(StructField));
	FOverriddenPropertyNode* Inner = Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, *Struct, ID(InnerField));
	Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Replace, *Inner, ID(LeafX));
	Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Replace, *Struct, ID(LeafY));
	FOverriddenPropertyNode* Map = Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, Root, ID(MapField));
	Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Add, *Map, KeyID(1));
	Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Remove, *Map, KeyID(2));
	FOverriddenPropertyNode* ModifiedKey = Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, *Map, KeyID(3));
	Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Replace, *ModifiedKey, ID(MapValueField));
	Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Replace, Root, ID(ArrayField));
	Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Replace, Root, ID(SetField));
	Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::None, Root, ID(EmptyLeafField));

	// 1. Into a set without an owner, as the capture copies a field's operations: under another node, with the copied field's ID
	{
		FOverriddenPropertySet Copy;
		FOverriddenPropertyNode* Copied = UE::EntityMetaData::Record::CopyOperationTree(Root, ID(CopiedField), Copy, Copy.GetRootOverriddenPropertyNode());
		if (TestNotNull(TEXT("Owner-less: the copy"), Copied))
		{
			TestTrue(TEXT("Owner-less: the copy has the ID it was given"), Copied->GetNodeID() == ID(CopiedField));
			TestTrue(TEXT("Owner-less: the copy is under the node given"), Copy.GetRootOverriddenPropertyNode().FindNode(ID(CopiedField)) == Copied);
			TArray<FString> Differences;
			CompareOperationTrees(Root, *Copied, TEXT("root"), Differences);
			for (const FString& Difference : Differences)
			{
				AddError(FString::Printf(TEXT("Owner-less: %s."), *Difference));
			}
			TestTrue(TEXT("Owner-less: the copy is the source tree node by node"), Differences.IsEmpty());
		}
	}

	// 2. Into an owned set, where an object ID is kept
	FOverriddenPropertyNode* ObjectArray = Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, Root, ID(ObjectArrayField));
	Source.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Add, *ObjectArray, ObjectID);
	{
		FOverriddenPropertySet Copy(GetTransientPackage());
		FOverriddenPropertyNode* Copied = UE::EntityMetaData::Record::CopyOperationTree(Root, ID(CopiedField), Copy, Copy.GetRootOverriddenPropertyNode());
		if (TestNotNull(TEXT("Owned: the copy"), Copied))
		{
			TArray<FString> Differences;
			CompareOperationTrees(Root, *Copied, TEXT("root"), Differences);
			for (const FString& Difference : Differences)
			{
				AddError(FString::Printf(TEXT("Owned: %s."), *Difference));
			}
			TestTrue(TEXT("Owned: the copy is the source tree node by node, object IDs included"), Differences.IsEmpty());
		}
	}

	// 3. An object ID into a set without an owner: copied as it is, with the rest
	{
		FOverriddenPropertySet Copy;
		FOverriddenPropertyNode* Copied = UE::EntityMetaData::Record::CopyOperationTree(Root, ID(CopiedField), Copy, Copy.GetRootOverriddenPropertyNode());
		if (TestNotNull(TEXT("Owner-less with an object ID: the copy"), Copied))
		{
			TArray<FString> Differences;
			CompareOperationTrees(Root, *Copied, TEXT("root"), Differences);
			for (const FString& Difference : Differences)
			{
				AddError(FString::Printf(TEXT("Owner-less with an object ID: %s."), *Difference));
			}
			TestTrue(TEXT("Owner-less with an object ID: the copy is the source tree node by node, object IDs included"), Differences.IsEmpty());
		}
	}
	return true;
}

/**
 * A class changed shape under its type name: bytes written with the KEB_RenamedOrRetypedPropertyConvertedOnLoad "saved" fields, read into
 * a type of the same name rebuilt from the "current" fields, must give what tagged loading gives for the same change -- the same bytes read
 * into the native current struct: renamed without redirect dropped, retyped converted (or dropped), the removed enum value
 * as _MAX. Field by field.
 */
class FEntityMetaDataGeneratedClassChangeTestBase : public FAutomationTestBase
{
public:
	FEntityMetaDataGeneratedClassChangeTestBase(const FString& InName, const bool bInComplexTask)
		: FAutomationTestBase(InName, bInComplexTask)
	{
	}

	/** The conversions log warnings by design. */
	virtual bool SuppressLogWarnings() override
	{
		return true;
	}
};

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedClassChangeTest, FEntityMetaDataGeneratedClassChangeTestBase, UE_ENTITY_METADATA_MANUAL_TESTS ".Generated.Values.ClassChangeAgainstTaggedLoading", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataGeneratedClassChangeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	UScriptStruct* SavedStruct = FEntityMetaDataKEBRetypedPropertySaved::StaticStruct();
	UScriptStruct* CurrentStruct = FEntityMetaDataKEBRetypedPropertyCurrent::StaticStruct();
	auto DuplicateFields = [](const UScriptStruct& From)
	{
		return [&From](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
		{
			for (TFieldIterator<FProperty> It(&From); It; ++It)
			{
				OutFields.Add(CastFieldChecked<FProperty>(FField::Duplicate(*It, &InOwner, It->GetFName())));
			}
		};
	};
	auto CopyByName = [](const UStruct& FromType, const void* From, const UStruct& ToType, void* To)
	{
		for (TFieldIterator<FProperty> It(&ToType); It; ++It)
		{
			const FProperty* Source = FromType.FindPropertyByName(It->GetFName());
			if (Source != nullptr && Source->SameType(*It))
			{
				It->CopyCompleteValue(It->ContainerPtrToValuePtr<void>(To), Source->ContainerPtrToValuePtr<void>(From));
			}
		}
	};

	// Before the change: the generated struct has the saved fields
	const FString TypeName = MakeGeneratedStructName(TEXT("Test"), TEXT("ClassChange"));
	const UScriptStruct* Before = MakeGeneratedStruct(TypeName, DuplicateFields(*SavedStruct));
	const FString BeforeName = Before->GetName();
	FEntityMetaDataKEBRetypedPropertySaved Saved;
	Saved.Unchanged = 5;
	Saved.RenamedOld = 5;
	Saved.Widened = -5;
	Saved.Narrowed = 300;
	Saved.BoolToInt = true;
	Saved.IntToBool = 2;
	Saved.ByteToInt = 200;
	Saved.FloatToInt = -2.75f;
	Saved.NameToString = FName(TEXT("Hello"));
	Saved.ColorToLinearColor = FColor(255, 0, 0, 255);
	Saved.EnumValueKept = EEntityMetaDataKEBRetypedPropertySavedEnum::Kept;
	Saved.EnumValueRemoved = EEntityMetaDataKEBRetypedPropertySavedEnum::Removed;
	FInstancedStruct BeforeValue(Before);
	CopyByName(*SavedStruct, &Saved, *Before, BeforeValue.GetMutableMemory());
	FOverriddenPropertySet WriteOverrides;
	WriteOverrides.GetRootOverriddenPropertyNode().SetOperation(EOverriddenPropertyOperation::Replace);
	TArray<uint8> Bytes;
	FTestRecordTables RecordTables;
	if (!TestTrue(TEXT("Written with the saved fields"), EncodeStructDelta(*Before, BeforeValue.GetMutableMemory(), nullptr, WriteOverrides, RecordTables.Tables, Bytes)))
	{
		return false;
	}

	// After the change: the same name, the current fields; the parent holds the current struct's defaults (sentinels)
	const UScriptStruct* After = MakeGeneratedStruct(TypeName, DuplicateFields(*CurrentStruct));
	TestEqual(TEXT("Same type name after the change"), After->GetName(), BeforeName);
	const FEntityMetaDataKEBRetypedPropertyCurrent Defaults;
	FInstancedStruct Parent(After);
	CopyByName(*CurrentStruct, &Defaults, *After, Parent.GetMutableMemory());
	FInstancedStruct Generated(After);
	FOverriddenPropertySet GeneratedOverrides;
	if (!TestTrue(TEXT("Read into the changed type"), DecodeStructDelta(*After, Parent.GetMemory(), Bytes, RecordTables.Tables, Generated.GetMutableMemory(), GeneratedOverrides)))
	{
		return false;
	}

	// Tagged loading of the same bytes into the current struct
	FEntityMetaDataKEBRetypedPropertyCurrent Loaded;
	FOverriddenPropertySet LoadedOverrides;
	if (!TestTrue(TEXT("Read into the native current struct"), DecodeStructDelta(*CurrentStruct, &Defaults, Bytes, RecordTables.Tables, &Loaded, LoadedOverrides)))
	{
		return false;
	}

	int32 NumCompared = 0;
	for (TFieldIterator<FProperty> It(CurrentStruct); It; ++It)
	{
		const FProperty* Field = After->FindPropertyByName(It->GetFName());
		if (!TestNotNull(*FString::Printf(TEXT("%s has a field"), *It->GetName()), Field))
		{
			continue;
		}
		FString GeneratedText;
		FString LoadedText;
		Field->ExportTextItem_InContainer(GeneratedText, Generated.GetMemory(), nullptr, nullptr, PPF_None);
		It->ExportTextItem_InContainer(LoadedText, &Loaded, nullptr, nullptr, PPF_None);
		TestEqual(*FString::Printf(TEXT("%s: the generated struct reads what tagged loading reads"), *It->GetName()), GeneratedText, LoadedText);
		++NumCompared;
	}
	AddInfo(FString::Printf(TEXT("%d fields compared"), NumCompared));

	// The KEB_RenamedOrRetypedPropertyConvertedOnLoad expectations themselves, on the generated value
	auto GetInt = [&](const TCHAR* Name) { return CastFieldChecked<FNumericProperty>(After->FindPropertyByName(Name))->GetSignedIntPropertyValue(After->FindPropertyByName(Name)->ContainerPtrToValuePtr<void>(Generated.GetMemory())); };
	TestEqual(TEXT("Unchanged loads as saved"), GetInt(TEXT("Unchanged")), int64(5));
	TestEqual(TEXT("Renamed without redirect: dropped"), GetInt(TEXT("RenamedNew")), int64(77));
	TestEqual(TEXT("int8 -5 into int64: -5"), GetInt(TEXT("Widened")), int64(-5));
	TestEqual(TEXT("int64 300 into int8: wraps to 44"), GetInt(TEXT("Narrowed")), int64(44));
	TestEqual(TEXT("float -2.75 into int32: -2"), GetInt(TEXT("FloatToInt")), int64(-2));
	return true;
}

/**
 * A subobject field leading back to an object it is under: the walks of the capture (CaptureSubObjects, CollectUnrecordedSavedValues) stop
 * at the object they are already walking instead of recursing without end, and the level is not representable (its readers return
 * Unavailable: a record's nested values form a tree, which cannot hold the cycle loading gives).
 *
 * Built in memory with the cycle types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not enabled):
 * an entity with an entity_metadata_nested_cycle_holder_component H, whose Node holds a node N, with rules recording every editable field of
 * the test types. Three cases, each captured (Write::CaptureComponentLevel) and recorded (Write::BuildEntityRecord) as a save would:
 *   - Tree: N's Next holds a new link. Representable, nothing logged.
 *   - Self: N's Next holds N itself. The header lists "Node" and "Node.Next" (N again), nothing under it; not representable.
 *   - Ancestor: N's Next holds a new node M under N, and M's Next holds N. The header lists "Node", "Node.Next" (M) and "Node.Next.Next"
 *     (N again), nothing under it; not representable.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesSubObjectCycleTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.SubObjectCycle", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesSubObjectCycleTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the subobject cycle test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	auto FindClass = [](const TCHAR* Name) -> UClass*
	{
		return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(Name);
	};
	UClass* HolderClass = FindClass(TEXT("entity_metadata_nested_cycle_holder_component"));
	UClass* NodeClass = FindClass(TEXT("entity_metadata_nested_cycle_node"));
	UClass* LinkClass = FindClass(TEXT("entity_metadata_nested_link"));
	UTEST_NOT_NULL("The cycle test type entity_metadata_nested_cycle_holder_component of the VerseContent plugin", HolderClass);
	UTEST_NOT_NULL("The cycle test type entity_metadata_nested_cycle_node of the VerseContent plugin", NodeClass);
	UTEST_NOT_NULL("The cycle test type entity_metadata_nested_link of the VerseContent plugin", LinkClass);
	const FObjectProperty* NodeField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Node")));
	const FObjectProperty* NextField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(NodeClass, TEXT("Next")));
	UTEST_NOT_NULL("The holder test type has its object field Node", NodeField);
	UTEST_NOT_NULL("The node test type has its object field Next", NextField);
	UTEST_TRUE("Node and Next are subobject fields", Generated::IsSubObjectField(*HolderClass, *NodeField) && Generated::IsSubObjectField(*NodeClass, *NextField));

	// The holder records every editable field of the test types, at every depth (registered for this test only)
	UTEST_NULL("The cycle holder has no rules outside a test", Rules::FindComponentRecordRulesClass(*HolderClass));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules([FindClass]() -> const UClass* { return FindClass(TEXT("entity_metadata_nested_cycle_holder_component")); }, [](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return Property.HasAnyPropertyFlags(CPF_Edit) && Property.GetOwnerClass() != nullptr && Property.GetOwnerClass()->GetName().Contains(TEXT("entity_metadata_nested_")); };
		return RecordRules;
	});

	AddExpectedMessagePlain(TEXT("an object it is under: the level is not representable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);
	AddExpectedMessagePlain(TEXT("an object it is under: its saved values are listed once"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);

	enum class ECase : uint8 { Tree, Self, Ancestor };
	for (const ECase Case : { ECase::Tree, ECase::Self, ECase::Ancestor })
	{
		const FString Label = Case == ECase::Tree ? TEXT("Tree") : Case == ECase::Self ? TEXT("Self") : TEXT("Ancestor");
		verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
		verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, TEXT("H"), *Entity);
		if (!TestNotNull(*(Label + TEXT(": the holder was added")), Holder))
		{
			continue;
		}
		UObject* Node = NewObject<UObject>(Holder, NodeClass, NAME_None, RF_Transactional);
		NodeField->SetObjectPropertyValue_InContainer(Holder, Node);
		// The header's paths hold the fields' property names (Verse names are mangled into them)
		const FEntityMetaDataRecordPath NodePath(NodeField->GetFName());
		const FEntityMetaDataRecordPath NodeNextPath = NodePath.Join(NextField->GetFName());
		TArray<FString> ExpectedPaths = { NodePath.ToString(), NodeNextPath.ToString() };
		if (Case == ECase::Tree)
		{
			NextField->SetObjectPropertyValue_InContainer(Node, NewObject<UObject>(Node, LinkClass, NAME_None, RF_Transactional));
		}
		else if (Case == ECase::Self)
		{
			NextField->SetObjectPropertyValue_InContainer(Node, Node);
		}
		else
		{
			UObject* Under = NewObject<UObject>(Node, NodeClass, NAME_None, RF_Transactional);
			NextField->SetObjectPropertyValue_InContainer(Node, Under);
			NextField->SetObjectPropertyValue_InContainer(Under, Node);
			ExpectedPaths.Add(NodeNextPath.Join(NextField->GetFName()).ToString());
		}
		const bool bCycle = Case != ECase::Tree;

		Tests::Hooks::FSimulatedSave Save(Entity);
		Record::FComponentLevel Level;
		if (!TestTrue(*(Label + TEXT(": captured")), Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level)))
		{
			continue;
		}
		TestEqual(*(Label + TEXT(": not representable only with a cycle")), Level.bNotRepresentable, bCycle);
		TArray<FString> Paths;
		if (const FEntityMetaDataComponentHeader* Header = Level.Header.GetPtrOrNull())
		{
			for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : Header->SubObjects)
			{
				Paths.Add(Pair.Key.ToString());
			}
		}
		Paths.Sort();
		ExpectedPaths.Sort();
		TestEqual(*(Label + TEXT(": the header's subobject property paths")), FString::Join(Paths, TEXT(", ")), FString::Join(ExpectedPaths, TEXT(", ")));

		FEntityMetaDataSavedRecord EntityRecord;
		Write::BuildEntityRecord(Save.GetContext(), *Entity, EntityRecord);
		TestEqual(*(Label + TEXT(": the record is not representable only with a cycle")), EntityRecord.bNotRepresentable, bCycle);
	}
	return true;
}

/**
 * The unrecorded saved values (FEntityMetaDataSavedComponentHeader::UnrecordedSavedValues) of objects saved whole hold every value their
 * package saves, not only the values differing from the archetype: a tracked object saves every property with an override operation,
 * whatever its value, and an object overridden whole (root operation Replace) saves every property. A value equal to the archetype when
 * saved still wins over a later class default change on loading, so a record rules change starting to record it must flag the level stale.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not
 * enabled): an entity with an entity_metadata_nested_holder_component, with rules registered for the test that record none of its
 * properties. Two cases, each captured as a save would (Write::CaptureComponentLevel):
 *   - Created: the holder's Detail holds a new entity_metadata_nested_detail D created at this level (its archetype is its class default
 *     object). D's Scale was edited to 2.0 then back to its class default 1.0: the override operation stays, the save writes Scale = 1.0,
 *     and the level lists "Detail.Scale" (and the field "Detail", which holds another object than the archetype's).
 *   - Replaced: the holder's override root is Replace (as content saved overridden whole restores it), and its Value is left at its class
 *     default 0.0: the save writes Value, and the level lists "Value".
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesUnrecordedSavedWholeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.UnrecordedSavedWhole", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesUnrecordedSavedWholeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	auto FindClass = [](const TCHAR* Name) -> UClass*
	{
		return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(Name);
	};
	UClass* HolderClass = FindClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindClass(TEXT("entity_metadata_nested_detail"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_holder_component)", HolderClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_detail)", DetailClass);
	const FProperty* ValueField = UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Value"));
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	const FDoubleProperty* ScaleField = CastField<FDoubleProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(DetailClass, TEXT("Scale")));
	UTEST_NOT_NULL("The holder test type has its field Value", ValueField);
	UTEST_NOT_NULL("The holder test type has its field Detail", DetailField);
	UTEST_NOT_NULL("The detail test type has its field Scale", ScaleField);
	UTEST_TRUE("Detail is a subobject field", Generated::IsSubObjectField(*HolderClass, *DetailField));

	// The holder records none of its properties (rules registered for this test only): every value its level saves is unrecorded
	UTEST_NULL("The holder has no rules outside a test", Rules::FindComponentRecordRulesClass(*HolderClass));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules([FindClass]() -> const UClass* { return FindClass(TEXT("entity_metadata_nested_holder_component")); }, [](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject&, const FProperty&) { return false; };
		return RecordRules;
	});

	// Marks InProperty of InOutObject overridden, as the details panel records an edit
	auto MarkOverridden = [](const FProperty& InProperty, UObject& InOutObject)
	{
		const FPropertyVisitorPath Path{ FPropertyVisitorInfo(&InProperty) };
		FOverridableManager::Get().PreOverrideProperty(&InOutObject, Path, EPropertyChangeType::ValueSet);
		FOverridableManager::Get().PostOverrideProperty(&InOutObject, Path, EPropertyChangeType::ValueSet);
	};
	auto Capture = [this](const FString& InLabel, verse::entity& InEntity, verse::component& InHolder, TArray<uint32>& OutHashes) -> bool
	{
		Tests::Hooks::FSimulatedSave Save(&InEntity);
		Record::FComponentLevel Level;
		if (!TestTrue(*(InLabel + TEXT(": captured")), Write::CaptureComponentLevel(Save.GetContext(), InHolder, Level)) || !TestTrue(*(InLabel + TEXT(": the level has a header")), Level.Header.IsSet()))
		{
			return false;
		}
		OutHashes = Level.Header->UnrecordedSavedValues;
		return true;
	};

	// Created: a new detail at this level, its Scale edited then set back to its class default
	{
		verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
		verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, TEXT("H"), *Entity);
		UTEST_NOT_NULL("Created: the holder was added", Holder);
		UTEST_TRUE("Created: the holder tracks its overrides", FOverridableManager::Get().GetOverriddenProperties(Holder) != nullptr);
		UObject* Detail = NewObject<UObject>(Holder, DetailClass, TEXT("CreatedDetail"), RF_Transactional);
		if (!FOverridableManager::Get().IsEnabled(Detail))
		{
			FOverridableManager::Get().Enable(Detail);
		}
		UTEST_TRUE("Created: the detail's archetype is its class default object", Detail->GetArchetype() == DetailClass->GetDefaultObject());
		DetailField->SetObjectPropertyValue_InContainer(Holder, Detail);
		MarkOverridden(*DetailField, *Holder);
		const double DefaultScale = ScaleField->GetPropertyValue_InContainer(DetailClass->GetDefaultObject());
		ScaleField->SetPropertyValue_InContainer(Detail, DefaultScale + 1.0);
		MarkOverridden(*ScaleField, *Detail);
		ScaleField->SetPropertyValue_InContainer(Detail, DefaultScale);
		MarkOverridden(*ScaleField, *Detail);
		const FOverriddenPropertySet* DetailOverrides = FOverridableManager::Get().GetOverriddenProperties(Detail);
		const FOverriddenPropertyNode* ScaleNode = DetailOverrides != nullptr ? DetailOverrides->GetRootOverriddenPropertyNode().FindNode(FOverriddenPropertyNodeID(ScaleField)) : nullptr;
		UTEST_TRUE("Created: Scale, back at its class default, keeps its override operation (the save writes it)", ScaleNode != nullptr && ScaleNode->GetOperation() != EOverriddenPropertyOperation::None);

		TArray<uint32> Hashes;
		if (Capture(TEXT("Created"), *Entity, *Holder, Hashes))
		{
			TestTrue(TEXT("Created: the field Detail is listed"), Hashes.Contains(Generated::HashPropertyPath(DetailField->GetName())));
			TestTrue(TEXT("Created: Detail.Scale, saved with its class default value, is listed"), Hashes.Contains(Generated::HashPropertyPath(DetailField->GetName() + TEXT(".") + ScaleField->GetName())));
		}
	}

	// Replaced: the holder overridden whole, its Value left at its class default
	{
		verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
		verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, TEXT("H"), *Entity);
		UTEST_NOT_NULL("Replaced: the holder was added", Holder);
		FOverridableManager::Get().RestoreOverrideOperation(Holder, EOverriddenPropertyOperation::Replace, /*bNeedsSubobjectTemplateInstantiation*/ false);
		const FOverriddenPropertySet* HolderOverrides = FOverridableManager::Get().GetOverriddenProperties(Holder);
		UTEST_TRUE("Replaced: the holder's override root is Replace", HolderOverrides != nullptr && HolderOverrides->GetRootOverriddenPropertyNode().GetOperation() == EOverriddenPropertyOperation::Replace);
		UTEST_TRUE("Replaced: Value holds its class default", ValueField->Identical_InContainer(Holder, HolderClass->GetDefaultObject()));

		TArray<uint32> Hashes;
		if (Capture(TEXT("Replaced"), *Entity, *Holder, Hashes))
		{
			TestTrue(TEXT("Replaced: Value, saved with its class default value, is listed"), Hashes.Contains(Generated::HashPropertyPath(ValueField->GetName())));
		}
	}
	return true;
}

/**
 * A single subobject field holding an object the save does not write, captured as a save would: read as loading gives it where the level
 * does not save the field, and the level flagged not representable where it does.
 *
 * Why: loading gives such a field the object its owner's archetype holds there (KEB_NullNonNullableFieldTakesArchetypeObject). Where the
 * level writes the field, the record would have to name that object, which its package does not save.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse): an entity with an
 * entity_metadata_nested_holder_component H, whose Detail holds an entity_metadata_nested_detail whose Noise holds an
 * entity_metadata_nested_noise, with rules recording every editable field of the test types. Each case is captured
 * (Write::CaptureComponentLevel) and recorded (Write::BuildEntityRecord) by a simulated save that leaves out one object
 * (Tests::Hooks::FSimulatedSave):
 *   - Inherited: the save leaves out the Detail instancing gave H, the field not set. Representable, and the header lists "Detail" under the
 *     name of the holder class default's Detail, the object loading gives the field.
 *   - FieldSet: H's Detail set, as the details panel sets it, to a new entity_metadata_nested_detail the save leaves out. Not representable,
 *     and the header has no entry "Detail".
 *   - OwnerSetHere: H's Detail set to a new entity_metadata_nested_detail D, which the save writes; the save leaves out D's Noise. Not
 *     representable; the header lists "Detail" and has no entry "Detail.Noise".
 *   - OwnerWhole: H overridden whole (root operation Replace, as content saved overridden whole restores it); the save leaves out the Detail
 *     instancing gave H. Not representable, and the header has no entry "Detail".
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesUnsavedSubObjectInSavedFieldTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.UnsavedSubObjectInSavedField", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesUnsavedSubObjectInSavedFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	auto FindClass = [](const TCHAR* Name) -> UClass*
	{
		return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(Name);
	};
	UClass* HolderClass = FindClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindClass(TEXT("entity_metadata_nested_detail"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_holder_component)", HolderClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_detail)", DetailClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	const FObjectProperty* NoiseField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(DetailClass, TEXT("Noise")));
	UTEST_NOT_NULL("The holder test type has its object field Detail", DetailField);
	UTEST_NOT_NULL("The detail test type has its object field Noise", NoiseField);
	UTEST_TRUE("Detail and Noise are subobject fields", Generated::IsSubObjectField(*HolderClass, *DetailField) && Generated::IsSubObjectField(*DetailClass, *NoiseField));
	const UObject* DefaultsDetail = DetailField->GetObjectPropertyValue_InContainer(HolderClass->GetDefaultObject());
	UTEST_NOT_NULL("The holder class default holds a Detail", DefaultsDetail);

	// The holder records every editable field of the test types, at every depth (registered for this test only)
	UTEST_NULL("The holder has no rules outside a test", Rules::FindComponentRecordRulesClass(*HolderClass));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules([FindClass]() -> const UClass* { return FindClass(TEXT("entity_metadata_nested_holder_component")); }, [](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return Property.HasAnyPropertyFlags(CPF_Edit) && Property.GetOwnerClass() != nullptr && Property.GetOwnerClass()->GetName().Contains(TEXT("entity_metadata_nested_")); };
		return RecordRules;
	});

	// The header's paths hold the fields' property names (Verse names are mangled into them)
	const FEntityMetaDataRecordPath DetailPath(DetailField->GetFName());
	const FEntityMetaDataRecordPath NoisePath = DetailPath.Join(NoiseField->GetFName());
	enum class ECase : uint8 { Inherited, FieldSet, OwnerSetHere, OwnerWhole };
	for (const ECase Case : { ECase::Inherited, ECase::FieldSet, ECase::OwnerSetHere, ECase::OwnerWhole })
	{
		const FString Label = Case == ECase::Inherited ? TEXT("Inherited") : Case == ECase::FieldSet ? TEXT("FieldSet") : Case == ECase::OwnerSetHere ? TEXT("OwnerSetHere") : TEXT("OwnerWhole");
		verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
		verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, TEXT("H"), *Entity);
		if (!TestNotNull(*(Label + TEXT(": the holder was added")), Holder))
		{
			continue;
		}
		const FOverriddenPropertySet* HolderOverrides = FOverridableManager::Get().GetOverriddenProperties(Holder);
		if (!TestTrue(*(Label + TEXT(": the holder tracks its overrides, and is not overridden whole")), HolderOverrides != nullptr && HolderOverrides->GetRootOverriddenPropertyNode().GetOperation() != EOverriddenPropertyOperation::Replace))
		{
			continue;
		}
		UObject* Instanced = DetailField->GetObjectPropertyValue_InContainer(Holder);
		const UObject* NotSaved = nullptr;
		if (Case == ECase::Inherited || Case == ECase::OwnerWhole)
		{
			NotSaved = Instanced;
			if (Case == ECase::OwnerWhole)
			{
				FOverridableManager::Get().RestoreOverrideOperation(Holder, EOverriddenPropertyOperation::Replace, /*bNeedsSubobjectTemplateInstantiation*/ false);
			}
		}
		else
		{
			UObject* New = NewObject<UObject>(Holder, DetailClass, NAME_None, RF_Transactional);
			UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*DetailField, [&]() { DetailField->SetObjectPropertyValue_InContainer(Holder, New); }, *Holder);
			NotSaved = Case == ECase::FieldSet ? New : NoiseField->GetObjectPropertyValue_InContainer(New);
		}
		if (!TestNotNull(*(Label + TEXT(": the object the save leaves out")), NotSaved))
		{
			continue;
		}
		const bool bExpectFlagged = Case != ECase::Inherited;

		Tests::Hooks::FSimulatedSave Save(Entity, { NotSaved });
		Record::FComponentLevel Level;
		if (!TestTrue(*(Label + TEXT(": captured")), Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level)))
		{
			continue;
		}
		TestEqual(*(Label + TEXT(": not representable only where the level saves the field")), Level.bNotRepresentable, bExpectFlagged);
		const FEntityMetaDataComponentHeader* Header = Level.Header.GetPtrOrNull();
		const FEntityMetaDataSavedComponentSubObjectEntry* DetailEntry = Header != nullptr ? Header->SubObjects.Find(DetailPath) : nullptr;
		if (Case == ECase::Inherited)
		{
			TestTrue(*(Label + TEXT(": Detail is the holder class default's Detail, as loading gives it")), DetailEntry != nullptr && DetailEntry->SubObjectName == DefaultsDetail->GetFName());
		}
		else if (Case == ECase::OwnerSetHere)
		{
			TestNotNull(*(Label + TEXT(": the new Detail, which the save writes, is listed")), DetailEntry);
			TestFalse(*(Label + TEXT(": the Noise the save leaves out is not listed")), Header != nullptr && Header->SubObjects.Contains(NoisePath));
		}
		else
		{
			TestNull(*(Label + TEXT(": the Detail the save leaves out is not listed")), DetailEntry);
		}

		FEntityMetaDataSavedRecord EntityRecord;
		Write::BuildEntityRecord(Save.GetContext(), *Entity, EntityRecord);
		TestEqual(*(Label + TEXT(": the record is not representable only where the level saves the field")), EntityRecord.bNotRepresentable, bExpectFlagged);
	}
	return true;
}

namespace UE::EntityMetaData::Tests::GeneratedValues
{

/** The live (not reinstanced away) class whose name ends with "-" InName: Verse prefixes the content subfolder ("<Folder>-<name>"). */
static UClass* FindNestedTestClass(const TCHAR* InName)
{
	return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(InName);
}

/**
 * Rules recording every editable field of the nested test types (entity_metadata_nested_types.verse), at every depth, for the component
 * class named InHolderClassName, as the NestedSubObjects test's rules do; registered only when the class has no rules yet (the same rules
 * whichever test registers them). Removed when the returned value is destroyed.
 */
static UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules EnsureNestedHolderRules(const TCHAR* InHolderClassName)
{
	const UClass* HolderClass = FindNestedTestClass(InHolderClassName);
	if (HolderClass == nullptr || UE::EntityMetaData::Rules::FindComponentRecordRulesClass(*HolderClass) != nullptr)
	{
		return UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules();
	}
	const FString HolderClassName(InHolderClassName);
	return UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules([HolderClassName]() -> const UClass* { return FindNestedTestClass(*HolderClassName); }, [](const UObject&)
	{
		UE::EntityMetaData::Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return Property.HasAnyPropertyFlags(CPF_Edit) && Property.GetOwnerClass() != nullptr && Property.GetOwnerClass()->GetName().Contains(TEXT("entity_metadata_nested_")); };
		return RecordRules;
	});
}

/**
 * The classes InComponentLevel's package saves, as its export table names them: the component, saved as InComponentName (of
 * InComponentClass), and the subobject of every header entry, at the entry's subobject name chain under the component, of the entry's class.
 */
static FEntityMetaDataExportClasses MakeExportClassesOf(const UClass& InComponentClass, FName InComponentName, const UE::EntityMetaData::Record::FComponentLevel& InComponentLevel)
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

/** The operation InComponentLevel's header overrides hold on its header entry at InSubObjectPropertyPath; None when they hold none. */
static EOverriddenPropertyOperation GetHeaderEntryOperation(const UE::EntityMetaData::Record::FComponentLevel& InComponentLevel, const FEntityMetaDataRecordPath& InSubObjectPropertyPath)
{
	const FMapProperty* MapProperty = CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentHeader, SubObjects)));
	const FOverriddenPropertyNode* MapNode = InComponentLevel.HeaderOverrides.GetRootOverriddenPropertyNode().FindNode(FOverriddenPropertyNodeID(MapProperty));
	const FOverriddenPropertyNode* EntryNode = MapNode != nullptr ? MapNode->FindNode(FOverriddenPropertyNodeID::FromMapKey(MapProperty->KeyProp, &InSubObjectPropertyPath)) : nullptr;
	return EntryNode != nullptr ? EntryNode->GetOperation() : EOverriddenPropertyOperation::None;
}

/** The header entries of InComponentLevel at InSubObjectPropertyPath or under it, by path. */
static TArray<FEntityMetaDataRecordPath> GetEntriesAtAndUnder(const UE::EntityMetaData::Record::FComponentLevel& InComponentLevel, const FEntityMetaDataRecordPath& InSubObjectPropertyPath)
{
	TArray<FEntityMetaDataRecordPath> Paths;
	const FString Prefix = InSubObjectPropertyPath.ToString();
	if (const FEntityMetaDataComponentHeader* Header = InComponentLevel.Header.GetPtrOrNull())
	{
		for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : Header->SubObjects)
		{
			const FString Key = Pair.Key.ToString();
			if (Key.Equals(Prefix, ESearchCase::IgnoreCase) || Key.StartsWith(Prefix + TEXT("."), ESearchCase::IgnoreCase) || Key.StartsWith(Prefix + TEXT("["), ESearchCase::IgnoreCase))
			{
				Paths.Add(Pair.Key);
			}
		}
	}
	return Paths;
}

} // namespace UE::EntityMetaData::Tests::GeneratedValues

/**
 * Values a level saved for an inherited subobject (values only) are dropped with the subobject's entries once the parent level's field holds
 * no subobject: the level's save wrote no reference, so loading leaves the field empty, and the subobject the values were saved for loads
 * with nothing referencing it.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not
 * enabled), with rules recording every editable field of the test types, each level captured as a save would (Write::CaptureComponentLevel)
 * and encoded over the holder class's defaults level:
 *   - the level H: an entity_metadata_nested_holder_component whose Detail, the one instancing gave it, has its Scale edited to 7: its header
 *     entry "Detail" is the level's own, values only (bValuesOnly);
 *   - the parent level Emptied: the class defaults level without its entries at "Detail" and under it, its payload converted to that header
 *     (built by hand: a live holder whose Detail is set to none, captured and read back over the class defaults, still has entries there).
 * H decoded over the class defaults keeps "Detail" with Scale 7 (the scenario). H decoded over Emptied has no entry at "Detail" nor under
 * it, and its payload has no field Detail: the values saved for Detail are dropped.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesValuesOnlyOverEmptiedFieldTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.ValuesOnlyOverEmptiedField", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesValuesOnlyOverEmptiedFieldTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindNestedTestClass(TEXT("entity_metadata_nested_detail"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_holder_component)", HolderClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_detail)", DetailClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	const FDoubleProperty* ScaleField = CastField<FDoubleProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(DetailClass, TEXT("Scale")));
	UTEST_NOT_NULL("The holder test type has its field Detail", DetailField);
	UTEST_NOT_NULL("The detail test type has its field Scale", ScaleField);
	UTEST_TRUE("Detail is a subobject field", Generated::IsSubObjectField(*HolderClass, *DetailField));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules = EnsureNestedHolderRules(TEXT("entity_metadata_nested_holder_component"));
	UTEST_TRUE("Rules apply to the holder", Rules::FindComponentRecordRulesClass(*HolderClass) != nullptr);

	// The header's paths hold the fields' property names (Verse names are mangled into them)
	const FEntityMetaDataRecordPath DetailPath(DetailField->GetFName());
	const FName ComponentName(TEXT("H"));
	Record::FComponentLevel Defaults;
	UTEST_TRUE("The holder's class defaults level, holding a Detail", Record::MakeDefaultsLevel(*HolderClass, Defaults) && Defaults.Header.IsSet() && Defaults.Header->SubObjects.Contains(DetailPath));

	// Captures InHolder as a save of its entity would, and encodes it over the class defaults level
	auto CaptureAndEncode = [this, &Defaults, HolderClass](const FString& InLabel, verse::entity& InEntity, verse::component& InHolder, Record::FComponentLevel& OutLevel, UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables& InOutTables, TArray<uint8>& OutHeader, TArray<uint8>& OutPayload) -> bool
	{
		Tests::Hooks::FSimulatedSave Save(&InEntity);
		return TestTrue(*(InLabel + TEXT(": captured")), Write::CaptureComponentLevel(Save.GetContext(), InHolder, OutLevel) && OutLevel.Header.IsSet() && !OutLevel.bNotRepresentable)
			&& TestTrue(*(InLabel + TEXT(": encoded over the class defaults")), UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*HolderClass, Defaults, OutLevel, InOutTables.Tables, OutHeader, OutPayload));
	};
	UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables RecordTables;

	// The level H: the Scale of the Detail instancing gave it edited, as the details panel edits it
	verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
	verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, ComponentName, *Entity);
	UTEST_NOT_NULL("H was added", Holder);
	UObject* Detail = DetailField->GetObjectPropertyValue_InContainer(Holder);
	UTEST_NOT_NULL("H's Detail, instanced from the class defaults", Detail);
	if (!FOverridableManager::Get().IsEnabled(Detail))
	{
		FOverridableManager::Get().Enable(Detail);
	}
	UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*ScaleField, [&]() { ScaleField->SetPropertyValue_InContainer(Detail, 7.0); }, *Detail);
	Record::FComponentLevel Level;
	TArray<uint8> HeaderBytes;
	TArray<uint8> PayloadBytes;
	if (!CaptureAndEncode(TEXT("H"), *Entity, *Holder, Level, RecordTables, HeaderBytes, PayloadBytes))
	{
		return false;
	}
	const FEntityMetaDataSavedComponentSubObjectEntry* SavedDetail = Level.Header->SubObjects.Find(DetailPath);
	UTEST_TRUE("H: Detail is the level's own entry, values only (premise)", SavedDetail != nullptr && SavedDetail->bValuesOnly && GetHeaderEntryOperation(Level, DetailPath) == EOverriddenPropertyOperation::Add);
	const FEntityMetaDataExportClasses ExportClasses = MakeExportClassesOf(*HolderClass, ComponentName, Level);

	// The scenario: over the class defaults, H keeps Detail with its Scale
	{
		Record::FComponentLevel OverDefaults;
		UTEST_TRUE("Over the class defaults: H resolves", Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, Defaults, ExportClasses, ComponentName, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, OverDefaults) && OverDefaults.Header.IsSet());
		UTEST_TRUE("Over the class defaults: H keeps its entry Detail", OverDefaults.Header->SubObjects.Contains(DetailPath));
		const FStructProperty* DetailValueField = OverDefaults.Payload.GetScriptStruct() != nullptr ? CastField<FStructProperty>(OverDefaults.Payload.GetScriptStruct()->FindPropertyByName(DetailPath[0].Field)) : nullptr;
		const FDoubleProperty* ScaleValueField = DetailValueField != nullptr && DetailValueField->Struct != nullptr ? CastField<FDoubleProperty>(DetailValueField->Struct->FindPropertyByName(ScaleField->GetFName())) : nullptr;
		UTEST_NOT_NULL("Over the class defaults: the payload holds Detail", DetailValueField);
		UTEST_NOT_NULL("Over the class defaults: the payload holds Detail's Scale", ScaleValueField);
		TestEqual(TEXT("Over the class defaults: Detail's Scale is H's"), ScaleValueField->GetPropertyValue_InContainer(DetailValueField->ContainerPtrToValuePtr<void>(OverDefaults.Payload.GetMemory())), 7.0);
	}

	// The parent level Emptied: the class defaults level without the entries at Detail and under it, its payload converted to that header (a
	// level whose Detail holds no subobject). Built by hand: a live holder whose Detail is set to none, captured and read back over the class
	// defaults, still has entries there
	Record::FComponentLevel Emptied;
	{
		FEntityMetaDataComponentHeader& EmptiedHeader = Emptied.Header.Emplace(Defaults.Header.GetValue());
		for (const FEntityMetaDataRecordPath& Path : GetEntriesAtAndUnder(Defaults, DetailPath))
		{
			EmptiedHeader.SubObjects.Remove(Path);
			EmptiedHeader.SubObjectClasses.Remove(Path);
		}
		UTEST_TRUE("Emptied: the payload converted to its header", Record::ConvertPayload(*HolderClass, Defaults.Header.GetPtrOrNull(), Defaults.Payload, &EmptiedHeader, Emptied.Payload));
		UTEST_TRUE(*FString::Printf(TEXT("Emptied: no entry at Detail nor under it (premise; entries: %s)"), *FString::JoinBy(GetEntriesAtAndUnder(Emptied, DetailPath), TEXT(", "), [](const FEntityMetaDataRecordPath& Path) { return Path.ToString(); })), GetEntriesAtAndUnder(Emptied, DetailPath).IsEmpty());
		UTEST_TRUE("Emptied: its payload has no field Detail (premise)", Emptied.Payload.GetScriptStruct() != nullptr && Emptied.Payload.GetScriptStruct()->FindPropertyByName(DetailPath[0].Field) == nullptr);
	}

	// H over Emptied: the field holds no subobject, so Detail's entry, the entries under it and their values go
	Record::FComponentLevel OverEmptied;
	UTEST_TRUE("Over Emptied: H resolves", Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, Emptied, ExportClasses, ComponentName, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, OverEmptied) && OverEmptied.Header.IsSet());
	const TArray<FEntityMetaDataRecordPath> LeftEntries = GetEntriesAtAndUnder(OverEmptied, DetailPath);
	TestTrue(*FString::Printf(TEXT("Over Emptied: no entry at Detail nor under it (entries: %s)"), *FString::JoinBy(LeftEntries, TEXT(", "), [](const FEntityMetaDataRecordPath& Path) { return Path.ToString(); })), LeftEntries.IsEmpty());
	TestTrue(TEXT("Over Emptied: no class at Detail"), OverEmptied.Header->FindSubObjectClassPath(DetailPath) == nullptr);
	TestTrue(TEXT("Over Emptied: the payload has no field Detail (the values saved for it are dropped)"), OverEmptied.Payload.GetScriptStruct() != nullptr && OverEmptied.Payload.GetScriptStruct()->FindPropertyByName(DetailPath[0].Field) == nullptr);
	TestFalse(TEXT("Over Emptied: Detail is not a new subobject of the level"), OverEmptied.NewSubObjects.Contains(DetailPath));
	return true;
}

/**
 * Under an archetype replacement (a subobject the save leaves out, in a field the level does not save: the capture walks the archetype's
 * subobject instead, with no header operation), the captured header's bValuesOnly flags are those the level's bytes read back: the decode
 * clears the flag on every entry the level does not write, so a flag the capture leaves set there would make the captured level differ from
 * the decoded one.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not
 * enabled): an entity_metadata_nested_holder_component H, untouched, captured by a simulated save that leaves out the Detail instancing gave
 * H (the Inherited case of Generated.Values.UnsavedSubObjectInSavedField): "Detail" names the holder class default's Detail, and the entries
 * under it its subobjects. Encoded and decoded over the holder class's defaults level, each entry at or under "Detail" has the same
 * bValuesOnly as captured.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesArchetypeReplacementRoundTripTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.ArchetypeReplacementRoundTrip", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesArchetypeReplacementRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_holder_component)", HolderClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	UTEST_NOT_NULL("The holder test type has its field Detail", DetailField);
	UTEST_TRUE("Detail, a subobject field", Generated::IsSubObjectField(*HolderClass, *DetailField));
	const UObject* DefaultsDetail = DetailField->GetObjectPropertyValue_InContainer(HolderClass->GetDefaultObject());
	UTEST_NOT_NULL("The holder class default holds a Detail", DefaultsDetail);
	const Tests::Hooks::FScopedComponentRecordRules HolderRules = EnsureNestedHolderRules(TEXT("entity_metadata_nested_holder_component"));
	UTEST_TRUE("Rules apply to the holder", Rules::FindComponentRecordRulesClass(*HolderClass) != nullptr);

	const FEntityMetaDataRecordPath DetailPath(DetailField->GetFName());
	const FName ComponentName(TEXT("H"));
	Record::FComponentLevel Defaults;
	UTEST_TRUE("The holder's class defaults level", Record::MakeDefaultsLevel(*HolderClass, Defaults) && Defaults.Header.IsSet());

	verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
	verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, ComponentName, *Entity);
	UTEST_NOT_NULL("H was added", Holder);
	const UObject* NotSaved = DetailField->GetObjectPropertyValue_InContainer(Holder);
	UTEST_NOT_NULL("H's Detail, which the save leaves out", NotSaved);
	Record::FComponentLevel Level;
	{
		Tests::Hooks::FSimulatedSave Save(Entity, { NotSaved });
		UTEST_TRUE("Captured", Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level) && Level.Header.IsSet());
	}
	const FEntityMetaDataSavedComponentSubObjectEntry* DetailEntry = Level.Header->SubObjects.Find(DetailPath);
	UTEST_TRUE("The scenario: Detail names the holder class default's Detail (an archetype replacement), with no operation", DetailEntry != nullptr && DetailEntry->SubObjectName == DefaultsDetail->GetFName() && GetHeaderEntryOperation(Level, DetailPath) == EOverriddenPropertyOperation::None);
	const TArray<FEntityMetaDataRecordPath> Captured = GetEntriesAtAndUnder(Level, DetailPath);
	TArray<FString> CapturedFlags;
	for (const FEntityMetaDataRecordPath& Path : Captured)
	{
		CapturedFlags.Add(FString::Printf(TEXT("%s=%d (operation %d)"), *Path.ToString(), Level.Header->SubObjects[Path].bValuesOnly ? 1 : 0, int32(GetHeaderEntryOperation(Level, Path))));
	}
	AddInfo(FString::Printf(TEXT("Captured entries at and under Detail: %s"), *FString::Join(CapturedFlags, TEXT(", "))));

	UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables RecordTables;
	TArray<uint8> HeaderBytes;
	TArray<uint8> PayloadBytes;
	UTEST_TRUE("Encoded over the class defaults", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*HolderClass, Defaults, Level, RecordTables.Tables, HeaderBytes, PayloadBytes));
	Record::FComponentLevel Decoded;
	UTEST_TRUE("Decoded over the class defaults", Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, Defaults, MakeExportClassesOf(*HolderClass, ComponentName, Level), ComponentName, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, Decoded) && Decoded.Header.IsSet());
	for (const FEntityMetaDataRecordPath& Path : Captured)
	{
		const FEntityMetaDataSavedComponentSubObjectEntry* DecodedEntry = Decoded.Header->SubObjects.Find(Path);
		if (!TestNotNull(*FString::Printf(TEXT("'%s': read back"), *Path.ToString()), DecodedEntry))
		{
			continue;
		}
		const bool bCapturedValuesOnly = Level.Header->SubObjects[Path].bValuesOnly;
		TestEqual(*FString::Printf(TEXT("'%s': bValuesOnly read back as captured (captured %d, read back %d)"), *Path.ToString(), bCapturedValuesOnly ? 1 : 0, DecodedEntry->bValuesOnly ? 1 : 0), DecodedEntry->bValuesOnly, bCapturedValuesOnly);
	}
	return true;
}

/**
 * An element of an array of subobjects that the level neither adds nor saves in a list it replaces is inherited, even when its archetype is
 * not under the archetype of the array's owner: a Verse class default that nests the element's initializer inside the owner's gives the
 * element the class default object (the component) as outer, not the owner. Instancing gives such an element from the archetype's element
 * (FArrayProperty::InstanceSubobjects tests the archetype only for elements marked Add), so loading reads its values from the parent level,
 * and the level does not hold it whole.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse): an
 * entity_metadata_nested_list_holder_component H, untouched, whose class default's Detail nests an entity_metadata_nested_list_detail whose
 * Noises nests two entity_metadata_nested_noise objects, with rules recording every editable field of the test types:
 *   - the scenario: each element of H's Detail.Noises has H as outer, and its archetype is not under the archetype of H's Detail;
 *   - captured as a save would (Write::CaptureComponentLevel): each element has its header entry "Detail.Noises[<element>]", not written by
 *     the level (no operation, bValuesOnly false), as for an element instancing gives from the archetype's element; the level is
 *     representable.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesNestedElementOuteredToComponentTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.NestedElementOuteredToComponent", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesNestedElementOuteredToComponentTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_list_holder_component"));
	UClass* ListDetailClass = FindNestedTestClass(TEXT("entity_metadata_nested_list_detail"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_list_holder_component, in entity_metadata_nested_types.verse)", HolderClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_list_detail, in entity_metadata_nested_types.verse)", ListDetailClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	const FArrayProperty* NoisesField = CastField<FArrayProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(ListDetailClass, TEXT("Noises")));
	UTEST_NOT_NULL("The holder test type has its field Detail", DetailField);
	UTEST_NOT_NULL("The list detail test type has its field Noises", NoisesField);
	UTEST_TRUE("The test types have their fields Detail and Noises", CastField<FObjectProperty>(NoisesField->Inner) != nullptr);
	const Tests::Hooks::FScopedComponentRecordRules HolderRules = EnsureNestedHolderRules(TEXT("entity_metadata_nested_list_holder_component"));
	UTEST_TRUE("Rules apply to the holder", Rules::FindComponentRecordRulesClass(*HolderClass) != nullptr);
	UTEST_TRUE("Noises is a subobject array field of the list detail under Detail", Generated::IsSubObjectArrayField(*ListDetailClass, *NoisesField));

	const FName ComponentName(TEXT("H"));
	verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
	verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, ComponentName, *Entity);
	UTEST_NOT_NULL("H was added", Holder);
	const UObject* Detail = DetailField->GetObjectPropertyValue_InContainer(Holder);
	UTEST_NOT_NULL("H's Detail, instanced from the class default", Detail);
	UTEST_TRUE("H's Detail, instanced from the class default, is a list detail", Detail->IsA(ListDetailClass) && Detail->GetArchetype() != nullptr);
	TArray<const UObject*> Elements;
	{
		FScriptArrayHelper Array(NoisesField, NoisesField->ContainerPtrToValuePtr<void>(Detail));
		const FObjectProperty* Inner = CastFieldChecked<FObjectProperty>(NoisesField->Inner);
		for (int32 Index = 0; Index < Array.Num(); ++Index)
		{
			Elements.Add(Inner->GetObjectPropertyValue(Array.GetRawPtr(Index)));
		}
	}
	UTEST_TRUE("H's Detail.Noises holds its two elements (entity_metadata_nested_types.verse)", Elements.Num() == 2 && !Elements.Contains(nullptr));
	for (const UObject* Element : Elements)
	{
		const UObject* ElementArchetype = Element->GetArchetype();
		UTEST_TRUE(*FString::Printf(TEXT("The scenario: element %s has H as outer, and its archetype is not under the archetype of H's Detail"), *Element->GetName()), Element->GetOuter() == Holder && ElementArchetype != nullptr && ElementArchetype->GetOuter() != Detail->GetArchetype());
	}

	Record::FComponentLevel Level;
	{
		Tests::Hooks::FSimulatedSave Save(Entity);
		UTEST_TRUE("Captured", Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level) && Level.Header.IsSet());
	}
	TestFalse(TEXT("The level is representable"), Level.bNotRepresentable);
	UTEST_TRUE("The level is not saved whole", Level.HeaderOverrides.GetRootOverriddenPropertyNode().GetOperation() != EOverriddenPropertyOperation::Replace);
	const FEntityMetaDataRecordPath DetailPath(DetailField->GetFName());
	TestEqual(TEXT("Detail is not written by the level"), GetHeaderEntryOperation(Level, DetailPath), EOverriddenPropertyOperation::None);
	for (const UObject* Element : Elements)
	{
		const FEntityMetaDataRecordPath ElementPath = DetailPath.Join(NoisesField->GetFName(), Element->GetFName());
		const FEntityMetaDataSavedComponentSubObjectEntry* Entry = Level.Header->SubObjects.Find(ElementPath);
		if (!TestNotNull(*FString::Printf(TEXT("'%s': listed"), *ElementPath.ToString()), Entry))
		{
			continue;
		}
		TestEqual(*FString::Printf(TEXT("'%s': not written by the level (inherited, not created at this level)"), *ElementPath.ToString()), GetHeaderEntryOperation(Level, ElementPath), EOverriddenPropertyOperation::None);
		TestFalse(*FString::Printf(TEXT("'%s': not values only"), *ElementPath.ToString()), Entry->bValuesOnly);
	}
	return true;
}

/**
 * A level captured at a save of an object with no override set does not represent what loading builds: without a set, the save writes
 * only the properties that differ from the archetype (overridable serialization is enabled only for an object with a set), so the record
 * cannot tell which values are the level's own. Such a level is not representable; an object with a set, even an empty one, and a new
 * subobject the level saves whole are unaffected.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not
 * enabled), with rules recording every editable field of the test types; each case is an entity_metadata_nested_holder_component H in an
 * entity of its own, captured with a simulated save of the entity (Write::CaptureComponentLevel with its save context):
 *   - WithSet: H untouched, with its override set (nothing recorded in it): representable;
 *   - ComponentWithoutSet: H's override set removed (FOverridableManager::Disable): not representable;
 *   - InheritedSubObjectWithoutSet: H keeps its set, the Detail instancing gave H has its set removed: not representable;
 *   - NewSubObjectWithoutSet: H's Detail set to a new entity_metadata_nested_detail, as the details panel sets it (the level saves it whole),
 *     the new object's set removed: representable.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesCaptureWithoutOverrideSetTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.CaptureWithoutOverrideSet", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesCaptureWithoutOverrideSetTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindNestedTestClass(TEXT("entity_metadata_nested_detail"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_holder_component)", HolderClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_detail)", DetailClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	UTEST_NOT_NULL("The holder test type has its field Detail", DetailField);
	UTEST_TRUE("Detail, a subobject field", Generated::IsSubObjectField(*HolderClass, *DetailField));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules = EnsureNestedHolderRules(TEXT("entity_metadata_nested_holder_component"));
	UTEST_TRUE("Rules apply to the holder", Rules::FindComponentRecordRulesClass(*HolderClass) != nullptr);

	enum class ECase : uint8 { WithSet, ComponentWithoutSet, InheritedSubObjectWithoutSet, NewSubObjectWithoutSet };
	for (const ECase Case : { ECase::WithSet, ECase::ComponentWithoutSet, ECase::InheritedSubObjectWithoutSet, ECase::NewSubObjectWithoutSet })
	{
		const FString Label = Case == ECase::WithSet ? TEXT("WithSet") : Case == ECase::ComponentWithoutSet ? TEXT("ComponentWithoutSet") : Case == ECase::InheritedSubObjectWithoutSet ? TEXT("InheritedSubObjectWithoutSet") : TEXT("NewSubObjectWithoutSet");
		verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
		verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, TEXT("H"), *Entity);
		if (!TestNotNull(*(Label + TEXT(": H was added")), Holder) || !TestNotNull(*(Label + TEXT(": H has an override set")), FOverridableManager::Get().GetOverriddenProperties(Holder)))
		{
			continue;
		}
		UObject* WithoutSet = nullptr;
		if (Case == ECase::ComponentWithoutSet)
		{
			WithoutSet = Holder;
		}
		else if (Case == ECase::InheritedSubObjectWithoutSet)
		{
			WithoutSet = DetailField->GetObjectPropertyValue_InContainer(Holder);
		}
		else if (Case == ECase::NewSubObjectWithoutSet)
		{
			UObject* New = NewObject<UObject>(Holder, DetailClass, NAME_None, RF_Transactional);
			UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*DetailField, [&]() { DetailField->SetObjectPropertyValue_InContainer(Holder, New); }, *Holder);
			WithoutSet = New;
		}
		if (Case != ECase::WithSet)
		{
			if (!TestNotNull(*(Label + TEXT(": the object whose set is removed")), WithoutSet))
			{
				continue;
			}
			FOverridableManager::Get().Disable(WithoutSet);
			if (!TestNull(*(Label + TEXT(": the object has no override set (premise)")), FOverridableManager::Get().GetOverriddenProperties(WithoutSet)))
			{
				continue;
			}
		}
		const bool bExpectNotRepresentable = Case == ECase::ComponentWithoutSet || Case == ECase::InheritedSubObjectWithoutSet;

		Record::FComponentLevel Level;
		{
			Tests::Hooks::FSimulatedSave Save(Entity);
			if (!TestTrue(*(Label + TEXT(": captured")), Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level)))
			{
				continue;
			}
		}
		TestEqual(*(Label + TEXT(": not representable exactly when an object the level does not save whole has no override set")), Level.bNotRepresentable, bExpectNotRepresentable);
	}
	return true;
}

/**
 * A values-only subobject whose field now holds another object (the parent level replaced it under another name) leaves the level not
 * representable when the level holds entries of its own under it: those entries describe objects under the subobject the values were saved
 * for, not under the one loading puts in the field.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not
 * enabled), with rules recording every editable field of the test types:
 *   - the level H: an entity_metadata_nested_holder_component whose Detail is the one instancing gave it, and whose Detail.Noise was replaced
 *     by a new entity_metadata_nested_noise created inside that Detail, as the details panel sets it: "Detail" is the level's own entry,
 *     values only, and "Detail.Noise" is the level's own subobject (Add, not values only); captured with a simulated save and encoded over
 *     the holder class's defaults level;
 *   - the parent level Renamed: the class defaults level whose Detail entry names an object of another name (E9_Detail), with its Noise
 *     under it.
 * H decoded over the class defaults is representable (the scenario). H decoded over Renamed has its Detail remapped to E9_Detail and is not
 * representable.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesValuesOnlyRemappedWithOwnEntriesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.ValuesOnlyRemappedWithOwnEntries", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesValuesOnlyRemappedWithOwnEntriesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindNestedTestClass(TEXT("entity_metadata_nested_detail"));
	UClass* NoiseClass = FindNestedTestClass(TEXT("entity_metadata_nested_noise"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_holder_component)", HolderClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_detail)", DetailClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_noise)", NoiseClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	const FObjectProperty* NoiseField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(DetailClass, TEXT("Noise")));
	UTEST_NOT_NULL("The holder test type has its field Detail", DetailField);
	UTEST_NOT_NULL("The detail test type has its field Noise", NoiseField);
	const Tests::Hooks::FScopedComponentRecordRules HolderRules = EnsureNestedHolderRules(TEXT("entity_metadata_nested_holder_component"));
	UTEST_TRUE("Rules apply to the holder", Rules::FindComponentRecordRulesClass(*HolderClass) != nullptr);

	const FEntityMetaDataRecordPath DetailPath(DetailField->GetFName());
	const FEntityMetaDataRecordPath NoisePath = DetailPath.Join(NoiseField->GetFName());
	const FName ComponentName(TEXT("H"));
	Record::FComponentLevel Defaults;
	UTEST_TRUE("The holder's class defaults level, holding Detail and Detail.Noise", Record::MakeDefaultsLevel(*HolderClass, Defaults) && Defaults.Header.IsSet() && Defaults.Header->SubObjects.Contains(DetailPath) && Defaults.Header->SubObjects.Contains(NoisePath));

	// The level H: a new Noise inside the Detail instancing gave H
	verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
	verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, ComponentName, *Entity);
	UTEST_NOT_NULL("H was added", Holder);
	UObject* Detail = DetailField->GetObjectPropertyValue_InContainer(Holder);
	UTEST_NOT_NULL("H's Detail, instanced from the class defaults", Detail);
	if (!FOverridableManager::Get().IsEnabled(Detail))
	{
		FOverridableManager::Get().Enable(Detail);
	}
	UObject* NewNoise = NewObject<UObject>(Detail, NoiseClass, NAME_None, RF_Transactional);
	UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*NoiseField, [&]() { NoiseField->SetObjectPropertyValue_InContainer(Detail, NewNoise); }, *Detail);
	Record::FComponentLevel Level;
	{
		Tests::Hooks::FSimulatedSave Save(Entity);
		UTEST_TRUE("H: captured, representable", Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level) && Level.Header.IsSet() && !Level.bNotRepresentable);
	}
	UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables RecordTables;
	TArray<uint8> HeaderBytes;
	TArray<uint8> PayloadBytes;
	UTEST_TRUE("H: encoded over the class defaults", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*HolderClass, Defaults, Level, RecordTables.Tables, HeaderBytes, PayloadBytes));
	const FEntityMetaDataSavedComponentSubObjectEntry* SavedDetail = Level.Header->SubObjects.Find(DetailPath);
	const FEntityMetaDataSavedComponentSubObjectEntry* SavedNoise = Level.Header->SubObjects.Find(NoisePath);
	UTEST_TRUE(*FString::Printf(TEXT("H: Detail is the level's own entry, values only (premise: operation %d)"), int32(GetHeaderEntryOperation(Level, DetailPath))), SavedDetail != nullptr && SavedDetail->bValuesOnly && GetHeaderEntryOperation(Level, DetailPath) == EOverriddenPropertyOperation::Add);
	UTEST_TRUE(*FString::Printf(TEXT("H: Detail.Noise is the level's own subobject (premise: operation %d)"), int32(GetHeaderEntryOperation(Level, NoisePath))), SavedNoise != nullptr && !SavedNoise->bValuesOnly && SavedNoise->SubObjectName == NewNoise->GetFName() && GetHeaderEntryOperation(Level, NoisePath) == EOverriddenPropertyOperation::Add);
	const FEntityMetaDataExportClasses ExportClasses = MakeExportClassesOf(*HolderClass, ComponentName, Level);

	// The scenario: over the class defaults, H resolves and is representable
	{
		Record::FComponentLevel OverDefaults;
		UTEST_TRUE("Over the class defaults: H resolves", Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, Defaults, ExportClasses, ComponentName, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, OverDefaults) && OverDefaults.Header.IsSet());
		TestFalse(TEXT("Over the class defaults: H is representable"), OverDefaults.bNotRepresentable);
	}

	// The parent level Renamed: its Detail is an object of another name, holding its Noise
	const FName RenamedDetailName(TEXT("E9_Detail"));
	Record::FComponentLevel Renamed = Defaults;
	{
		FEntityMetaDataComponentHeader& Header = Renamed.Header.GetValue();
		const FName NoiseName = Header.SubObjects[NoisePath].SubObjectName;
		Header.SubObjects[DetailPath].SubObjectName = RenamedDetailName;
		Header.SubObjects[DetailPath].SubObjectNameChain = { RenamedDetailName };
		Header.SubObjects[NoisePath].SubObjectNameChain = { RenamedDetailName, NoiseName };
	}
	Record::FComponentLevel OverRenamed;
	UTEST_TRUE("Over Renamed: H resolves", Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, Renamed, ExportClasses, ComponentName, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, OverRenamed) && OverRenamed.Header.IsSet());
	const FEntityMetaDataSavedComponentSubObjectEntry* DecodedDetail = OverRenamed.Header->SubObjects.Find(DetailPath);
	AddInfo(FString::Printf(TEXT("Over Renamed: Detail names %s; entries at and under Detail: %s"), DecodedDetail != nullptr ? *DecodedDetail->SubObjectName.ToString() : TEXT("none"), *FString::JoinBy(GetEntriesAtAndUnder(OverRenamed, DetailPath), TEXT(", "), [](const FEntityMetaDataRecordPath& Path) { return Path.ToString(); })));
	TestTrue(TEXT("Over Renamed: H's Detail is remapped to the parent level's object (the scenario)"), DecodedDetail != nullptr && DecodedDetail->SubObjectName == RenamedDetailName);
	TestTrue(TEXT("Over Renamed: H is not representable (its own Detail.Noise describes an object under the Detail its values were saved for)"), OverRenamed.bNotRepresentable);
	return true;
}

/**
 * A subobject whose package saved it with a class that is not in memory any more (renamed without a redirect, or deleted from the code):
 * loading cannot create the subobject with that class and instances the field from the owner's archetype instead, with that class's values
 * (measured against loading by Parity.SubObjectClassRename, variant NoClassRedirect). So the record keeps the class its header names:
 * Record::ApplyExportSubObjectClasses changes nothing and leaves the level representable (its class's package is not on disk, see
 * Generated.Values.SavedSubObjectClassNotLoaded for one that is), Record::KeepsAnyExportSubObjectClass answers false, and the level decodes with
 * EInheritedSubObjectClasses::KeepExportClass as with FromParentLevel.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not
 * enabled), with rules recording every editable field of the test types:
 *   - the level H: an entity_metadata_nested_holder_component left untouched, so its Detail (the one instancing gave it) is inherited, not
 *     an entry of the level's own; captured with a simulated save and encoded over the holder class's defaults level;
 *   - two sets of export classes for H's package: Saved, where H's Detail is of entity_metadata_nested_detail (its class in memory), and
 *     Missing, where it is of /Script/EntityMetaDataTestMissingModule.EntityMetaDataTestMissingDetail (no such class).
 * Saved: the saved class is the header's, nothing to keep, and H decodes. Missing: the entry keeps the header's class,
 * KeepsAnyExportSubObjectClass is false, and H decodes with KeepExportClass and with FromParentLevel.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesSavedSubObjectClassMissingTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.SavedSubObjectClassMissing", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesSavedSubObjectClassMissingTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindNestedTestClass(TEXT("entity_metadata_nested_detail"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_holder_component)", HolderClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_detail)", DetailClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	UTEST_NOT_NULL("The holder's field Detail", DetailField);
	const Tests::Hooks::FScopedComponentRecordRules HolderRules = EnsureNestedHolderRules(TEXT("entity_metadata_nested_holder_component"));
	UTEST_TRUE("Rules apply to the holder", Rules::FindComponentRecordRulesClass(*HolderClass) != nullptr);
	// Not expected, but tolerated: the checks below are on the results
	AddExpectedMessagePlain(TEXT("Entity metadata:"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	const FEntityMetaDataRecordPath DetailPath(DetailField->GetFName());
	const FName ComponentName(TEXT("H"));
	Record::FComponentLevel Defaults;
	UTEST_TRUE("The holder's class defaults level, holding a Detail", Record::MakeDefaultsLevel(*HolderClass, Defaults) && Defaults.Header.IsSet() && Defaults.Header->SubObjects.Contains(DetailPath));

	// The level H: untouched, its Detail inherited
	verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
	verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, ComponentName, *Entity);
	UTEST_NOT_NULL("H was added", Holder);
	UTEST_NOT_NULL("H's Detail, instanced from the class defaults", DetailField->GetObjectPropertyValue_InContainer(Holder));
	Record::FComponentLevel Level;
	{
		Tests::Hooks::FSimulatedSave Save(Entity);
		UTEST_TRUE("H: captured", Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level) && Level.Header.IsSet());
	}
	UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables RecordTables;
	TArray<uint8> HeaderBytes;
	TArray<uint8> PayloadBytes;
	UTEST_TRUE("H: encoded over the class defaults", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*HolderClass, Defaults, Level, RecordTables.Tables, HeaderBytes, PayloadBytes));
	const FEntityMetaDataSavedComponentSubObjectEntry* SavedDetail = Level.Header->SubObjects.Find(DetailPath);
	UTEST_NOT_NULL("H: Detail is listed", SavedDetail);
	UTEST_TRUE("H: Detail is listed, not an entry of the level's own (premise)", !SavedDetail->SubObjectNameChain.IsEmpty() && GetHeaderEntryOperation(Level, DetailPath) == EOverriddenPropertyOperation::None);

	// The export classes of H's package: every listed subobject of the class the header names, Detail's of the class given
	const FSoftClassPath MissingClassPath(TEXT("/Script/EntityMetaDataTestMissingModule.EntityMetaDataTestMissingDetail"));
	auto MakeExportClasses = [HolderClass, ComponentName, SavedDetail, &Level](const FSoftClassPath& InDetailClass)
	{
		FEntityMetaDataExportClasses ExportClasses = MakeExportClassesOf(*HolderClass, ComponentName, Level);
		TArray<FName> Names = { ComponentName };
		Names.Append(SavedDetail->SubObjectNameChain);
		ExportClasses.ClassesByExportKey.Add(FEntityMetaDataExportClasses::MakeExportKey(Names), InDetailClass);
		return ExportClasses;
	};
	const FSoftClassPath* DefaultsDetailClass = Defaults.Header->FindSubObjectClassPath(DetailPath);
	UTEST_NOT_NULL("The class defaults name Detail's class", DefaultsDetailClass);

	for (const bool bMissing : { false, true })
	{
		const TCHAR* Case = bMissing ? TEXT("Missing") : TEXT("Saved");
		const FEntityMetaDataExportClasses ExportClasses = MakeExportClasses(bMissing ? MissingClassPath : FSoftClassPath(DetailClass));

		FEntityMetaDataComponentHeader Header = Defaults.Header.GetValue();
		bool bNotRepresentable = true;
		TestFalse(*FString::Printf(TEXT("%s: ApplyExportSubObjectClasses changes nothing"), Case), Record::ApplyExportSubObjectClasses(ExportClasses, ComponentName, Header, bNotRepresentable));
		TestFalse(*FString::Printf(TEXT("%s: ApplyExportSubObjectClasses leaves the level representable"), Case), bNotRepresentable);
		const FSoftClassPath* AppliedClass = Header.FindSubObjectClassPath(DetailPath);
		TestTrue(*FString::Printf(TEXT("%s: Detail keeps the header's class (%s)"), Case, AppliedClass != nullptr ? *AppliedClass->ToString() : TEXT("none")), AppliedClass != nullptr && *AppliedClass == *DefaultsDetailClass);
		TestFalse(*FString::Printf(TEXT("%s: KeepsAnyExportSubObjectClass is false"), Case), Record::KeepsAnyExportSubObjectClass(Defaults.Header.GetValue(), ExportClasses, ComponentName));

		Record::FComponentLevel KeepDecoded;
		TestTrue(*FString::Printf(TEXT("%s: H decodes with KeepExportClass"), Case), Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, Defaults, ExportClasses, ComponentName, Record::EInheritedSubObjectClasses::KeepExportClass, RecordTables.Tables, KeepDecoded));
		Record::FComponentLevel ParentDecoded;
		TestTrue(*FString::Printf(TEXT("%s: H decodes with FromParentLevel"), Case), Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, Defaults, ExportClasses, ComponentName, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, ParentDecoded));
		const TArray<FString> HeaderDifferences = DifferingLeaves(KeepDecoded.Header, ParentDecoded.Header);
		const TArray<FString> PayloadDifferences = DifferingLeaves(KeepDecoded.Payload, ParentDecoded.Payload);
		TestTrue(*FString::Printf(TEXT("%s: both modes decode the same header (differs at: %s)"), Case, *FString::Join(HeaderDifferences, TEXT(", "))), HeaderDifferences.IsEmpty());
		TestTrue(*FString::Printf(TEXT("%s: both modes decode the same payload (differs at: %s)"), Case, *FString::Join(PayloadDifferences, TEXT(", "))), PayloadDifferences.IsEmpty());
		TestEqual(*FString::Printf(TEXT("%s: both modes agree on representability"), Case), KeepDecoded.bNotRepresentable, ParentDecoded.bNotRepresentable);
	}
	return true;
}

/**
 * A subobject whose package saved it with a class that is not in memory but whose package is on disk (a Blueprint class not loaded yet):
 * loading would load the class and create the subobject with it, whose values the record cannot read, so the level is not represented.
 * Record::ApplyExportSubObjectClasses keeps the header's class and sets bOutNotRepresentable, Record::KeepsAnyExportSubObjectClass answers
 * true, and the level decoded with EInheritedSubObjectClasses::KeepExportClass is not representable (with FromParentLevel, which applies
 * no saved class, it is).
 *
 * Built as Generated.Values.SavedSubObjectClassMissing (the level H, an untouched entity_metadata_nested_holder_component of the
 * VerseContent plugin's nested types, encoded over the holder class's defaults), with H's Detail saved, in the export classes of H's
 * package, as:
 *   - NotLoaded: /Engine/EngineMaterials/DefaultMaterial.EntityMetaDataTestNotLoadedDetail, a class path in a package on disk that holds
 *     no such class: no class is in memory at the path and its package is on disk, as for a Blueprint class not loaded yet (a class the
 *     test loaded could not be unloaded reliably);
 *   - VerseMissing: EntityMetaDataTestMissingDetail in the package of the nested types (/VerseContent/_Verse), a Verse class that does not
 *     exist (deleted, renamed without a redirect): its package is not on disk, the header's class is kept and the level stays representable.
 * Also pinned: the packages of Verse classes in memory (the nested types', and a Verse asset class's, /VerseContent/_Verse/Assets) are not
 * on disk, so a Verse class that is not in memory is always taken for one that does not exist.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesSavedSubObjectClassNotLoadedTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.SavedSubObjectClassNotLoaded", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesSavedSubObjectClassNotLoadedTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindNestedTestClass(TEXT("entity_metadata_nested_detail"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_holder_component)", HolderClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_detail)", DetailClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	UTEST_NOT_NULL("The holder's field Detail", DetailField);
	const Tests::Hooks::FScopedComponentRecordRules HolderRules = EnsureNestedHolderRules(TEXT("entity_metadata_nested_holder_component"));
	UTEST_TRUE("Rules apply to the holder", Rules::FindComponentRecordRulesClass(*HolderClass) != nullptr);
	// Not expected, but tolerated: the checks below are on the results
	AddExpectedMessagePlain(TEXT("Entity metadata:"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	// The Verse packages are not on disk: a Verse class not in memory reads as one that does not exist
	const FString VerseClassPackage = DetailClass->GetPackage()->GetName();
	const FString VerseAssetClassPackage = FSoftObjectPath(SecondMaterialClassPath).GetLongPackageName();
	AddInfo(FString::Printf(TEXT("Verse class package %s, Verse asset class package %s"), *VerseClassPackage, *VerseAssetClassPackage));
	TestFalse(TEXT("The package of a Verse class in memory is not on disk"), FPackageName::DoesPackageExist(VerseClassPackage));
	TestFalse(TEXT("The package of a Verse asset class is not on disk"), FPackageName::DoesPackageExist(VerseAssetClassPackage));

	const FEntityMetaDataRecordPath DetailPath(DetailField->GetFName());
	const FName ComponentName(TEXT("H"));
	Record::FComponentLevel Defaults;
	UTEST_TRUE("The holder's class defaults level, holding a Detail", Record::MakeDefaultsLevel(*HolderClass, Defaults) && Defaults.Header.IsSet() && Defaults.Header->SubObjects.Contains(DetailPath));

	// The level H: untouched, its Detail inherited
	verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
	verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, ComponentName, *Entity);
	UTEST_NOT_NULL("H was added", Holder);
	Record::FComponentLevel Level;
	{
		Tests::Hooks::FSimulatedSave Save(Entity);
		UTEST_TRUE("H: captured", Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level) && Level.Header.IsSet());
	}
	UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables RecordTables;
	TArray<uint8> HeaderBytes;
	TArray<uint8> PayloadBytes;
	UTEST_TRUE("H: encoded over the class defaults", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*HolderClass, Defaults, Level, RecordTables.Tables, HeaderBytes, PayloadBytes));
	const FEntityMetaDataSavedComponentSubObjectEntry* SavedDetail = Level.Header->SubObjects.Find(DetailPath);
	UTEST_NOT_NULL("H: Detail is listed", SavedDetail);
	UTEST_TRUE("H: Detail is listed, not an entry of the level's own (premise)", !SavedDetail->SubObjectNameChain.IsEmpty() && GetHeaderEntryOperation(Level, DetailPath) == EOverriddenPropertyOperation::None);
	const FSoftClassPath* DefaultsDetailClass = Defaults.Header->FindSubObjectClassPath(DetailPath);
	UTEST_NOT_NULL("The class defaults name Detail's class", DefaultsDetailClass);

	struct FCase
	{
		const TCHAR* Name;
		FSoftClassPath SavedDetailClass;
		bool bNotRepresentable;
	};
	const FCase Cases[] =
	{
		{ TEXT("NotLoaded"), FSoftClassPath(TEXT("/Engine/EngineMaterials/DefaultMaterial.EntityMetaDataTestNotLoadedDetail")), true },
		{ TEXT("VerseMissing"), FSoftClassPath(VerseClassPackage + TEXT(".EntityMetaDataTestMissingDetail")), false },
	};
	for (const FCase& Case : Cases)
	{
		const FString SavedPackage = Case.SavedDetailClass.GetLongPackageName();
		TestTrue(*FString::Printf(TEXT("%s: no class is in memory at %s (premise)"), Case.Name, *Case.SavedDetailClass.ToString()), Generated::FindClassOfPath(Case.SavedDetailClass) == nullptr);
		TestEqual(*FString::Printf(TEXT("%s: whether the package %s is on disk (premise)"), Case.Name, *SavedPackage), FPackageName::DoesPackageExist(SavedPackage), Case.bNotRepresentable);

		FEntityMetaDataExportClasses ExportClasses = MakeExportClassesOf(*HolderClass, ComponentName, Level);
		TArray<FName> Names = { ComponentName };
		Names.Append(SavedDetail->SubObjectNameChain);
		ExportClasses.ClassesByExportKey.Add(FEntityMetaDataExportClasses::MakeExportKey(Names), Case.SavedDetailClass);

		FEntityMetaDataComponentHeader Header = Defaults.Header.GetValue();
		bool bNotRepresentable = !Case.bNotRepresentable;
		TestFalse(*FString::Printf(TEXT("%s: ApplyExportSubObjectClasses changes no class"), Case.Name), Record::ApplyExportSubObjectClasses(ExportClasses, ComponentName, Header, bNotRepresentable));
		TestEqual(*FString::Printf(TEXT("%s: ApplyExportSubObjectClasses reports the level not representable"), Case.Name), bNotRepresentable, Case.bNotRepresentable);
		const FSoftClassPath* AppliedClass = Header.FindSubObjectClassPath(DetailPath);
		TestTrue(*FString::Printf(TEXT("%s: Detail keeps the header's class (%s)"), Case.Name, AppliedClass != nullptr ? *AppliedClass->ToString() : TEXT("none")), AppliedClass != nullptr && *AppliedClass == *DefaultsDetailClass);
		TestEqual(*FString::Printf(TEXT("%s: KeepsAnyExportSubObjectClass"), Case.Name), Record::KeepsAnyExportSubObjectClass(Defaults.Header.GetValue(), ExportClasses, ComponentName), Case.bNotRepresentable);

		Record::FComponentLevel KeepDecoded;
		TestTrue(*FString::Printf(TEXT("%s: H decodes with KeepExportClass"), Case.Name), Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, Defaults, ExportClasses, ComponentName, Record::EInheritedSubObjectClasses::KeepExportClass, RecordTables.Tables, KeepDecoded));
		TestEqual(*FString::Printf(TEXT("%s: H decoded with KeepExportClass is not representable"), Case.Name), KeepDecoded.bNotRepresentable, Case.bNotRepresentable);
		Record::FComponentLevel ParentDecoded;
		TestTrue(*FString::Printf(TEXT("%s: H decodes with FromParentLevel"), Case.Name), Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, Defaults, ExportClasses, ComponentName, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, ParentDecoded));
		TestFalse(*FString::Printf(TEXT("%s: H decoded with FromParentLevel is representable"), Case.Name), ParentDecoded.bNotRepresentable);
	}
	return true;
}

/**
 * A subobject new at its level under another subobject new at that level is listed among the level's new subobjects
 * (FComponentLevel::NewSubObjects), as its owner is: both start from their class defaults, so the decode's check of default subobjects
 * (CheckNewSubObjectDefaults) covers every depth.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not
 * enabled), with rules recording every editable field of the test types:
 *   - the level H: an entity_metadata_nested_holder_component whose Detail is set, as the details panel sets it, to a new
 *     entity_metadata_nested_detail NewDetail, whose Noise holds a new entity_metadata_nested_noise NewNoise (neither name is one the
 *     class defaults hold), captured with a simulated save;
 *   - its payload converted over the holder class's defaults level (Record::ConvertPayload): NewDetail has no archetype in the parent
 *     level, and NewNoise none under NewDetail's class default object.
 * The new subobjects listed: "Detail" (an owner whose archetype is the parent level) and "Detail.Noise" (an owner new at the level too).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesNestedNewSubObjectTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.NestedNewSubObject", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesNestedNewSubObjectTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindNestedTestClass(TEXT("entity_metadata_nested_detail"));
	UClass* NoiseClass = FindNestedTestClass(TEXT("entity_metadata_nested_noise"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_holder_component)", HolderClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_detail)", DetailClass);
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_noise)", NoiseClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	const FObjectProperty* NoiseField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(DetailClass, TEXT("Noise")));
	UTEST_NOT_NULL("The holder test type has its object field Detail", DetailField);
	UTEST_NOT_NULL("The detail test type has its object field Noise", NoiseField);
	UTEST_TRUE("Detail and Noise are subobject fields", Generated::IsSubObjectField(*HolderClass, *DetailField) && Generated::IsSubObjectField(*DetailClass, *NoiseField));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules = EnsureNestedHolderRules(TEXT("entity_metadata_nested_holder_component"));
	UTEST_TRUE("Rules apply to the holder", Rules::FindComponentRecordRulesClass(*HolderClass) != nullptr);

	const FEntityMetaDataRecordPath DetailPath(DetailField->GetFName());
	const FEntityMetaDataRecordPath NoisePath = DetailPath.Join(NoiseField->GetFName());
	Record::FComponentLevel Defaults;
	UTEST_TRUE("The holder's class defaults level", Record::MakeDefaultsLevel(*HolderClass, Defaults) && Defaults.Header.IsSet());

	verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
	verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, TEXT("H"), *Entity);
	UTEST_NOT_NULL("H was added", Holder);
	UObject* NewDetail = NewObject<UObject>(Holder, DetailClass, TEXT("NewDetail"), RF_Transactional);
	UObject* NewNoise = NewObject<UObject>(NewDetail, NoiseClass, TEXT("NewNoise"), RF_Transactional);
	NoiseField->SetObjectPropertyValue_InContainer(NewDetail, NewNoise);
	UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*DetailField, [&]() { DetailField->SetObjectPropertyValue_InContainer(Holder, NewDetail); }, *Holder);

	Record::FComponentLevel Level;
	{
		Tests::Hooks::FSimulatedSave Save(Entity);
		UTEST_TRUE("H: captured", Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level) && Level.Header.IsSet());
	}
	const FEntityMetaDataSavedComponentSubObjectEntry* DetailEntry = Level.Header->SubObjects.Find(DetailPath);
	const FEntityMetaDataSavedComponentSubObjectEntry* NoiseEntry = Level.Header->SubObjects.Find(NoisePath);
	UTEST_TRUE("H: the header lists NewDetail at Detail and NewNoise at Detail.Noise (premise)", DetailEntry != nullptr && DetailEntry->SubObjectName == NewDetail->GetFName() && NoiseEntry != nullptr && NoiseEntry->SubObjectName == NewNoise->GetFName());

	FInstancedStruct Converted;
	TArray<FEntityMetaDataRecordPath> NewSubObjects;
	UTEST_TRUE("H: payload converted over the class defaults", Record::ConvertPayload(*HolderClass, Defaults.Header.GetPtrOrNull(), Defaults.Payload, Level.Header.GetPtrOrNull(), Converted, &NewSubObjects));
	const FString Listed = FString::JoinBy(NewSubObjects, TEXT(", "), [](const FEntityMetaDataRecordPath& Path) { return Path.ToString(); });
	TestTrue(*FString::Printf(TEXT("Detail is a new subobject (listed: %s)"), *Listed), NewSubObjects.Contains(DetailPath));
	TestTrue(*FString::Printf(TEXT("Detail.Noise, new under the new Detail, is a new subobject too (listed: %s)"), *Listed), NewSubObjects.Contains(NoisePath));
	return true;
}

/**
 * A single subobject field the level saves empty, where the owner's archetype holds a subobject, makes the level not representable: the
 * level writes no operation for the field, so the record would keep the archetype's subobject, which loading does not give.
 *
 * Built in memory with the nested types of the VerseContent plugin (entity_metadata_nested_types.verse; not checked where it is not
 * enabled), with rules recording every editable field of the test types, each holder captured (Write::CaptureComponentLevel) and recorded
 * (Write::BuildEntityRecord) by a simulated save:
 *   - Untouched: an entity_metadata_nested_holder_component whose Detail is the one instancing gave it. Representable.
 *   - Emptied: an entity_metadata_nested_holder_component whose Detail is set to none and recorded as set through the override manager, as
 *     for a field declared in C++ that may be empty (a Verse object field is non-nullable, so its setter refuses none; the holder class
 *     default, its archetype, holds a Detail). Not representable, and the header has no entry "Detail".
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesFieldSavedEmptyTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Values.FieldSavedEmpty", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesFieldSavedEmptyTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedValues;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindNestedTestClass(TEXT("entity_metadata_nested_holder_component"));
	UTEST_NOT_NULL("The nested test types of the VerseContent plugin (entity_metadata_nested_holder_component)", HolderClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(UE::EntityMetaData::Tests::Utils::FindByVerseName(HolderClass, TEXT("Detail")));
	UTEST_NOT_NULL("The holder test type has its field Detail", DetailField);
	UTEST_TRUE("Detail, a subobject field", Generated::IsSubObjectField(*HolderClass, *DetailField));
	UTEST_NOT_NULL("The holder class default holds a Detail", DetailField->GetObjectPropertyValue_InContainer(HolderClass->GetDefaultObject()));
	const Tests::Hooks::FScopedComponentRecordRules HolderRules = EnsureNestedHolderRules(TEXT("entity_metadata_nested_holder_component"));
	UTEST_TRUE("Rules apply to the holder", Rules::FindComponentRecordRulesClass(*HolderClass) != nullptr);

	const FEntityMetaDataRecordPath DetailPath(DetailField->GetFName());
	for (const bool bEmptied : { false, true })
	{
		const FString Label = bEmptied ? TEXT("Emptied") : TEXT("Untouched");
		verse::entity* Entity = NewObject<verse::entity>(GetTransientPackage(), verse::entity::StaticClass(), NAME_None, RF_Transactional);
		verse::component* Holder = UE::EntityMetaData::Tests::Utils::AddComponentNamed(HolderClass, TEXT("H"), *Entity);
		if (!TestNotNull(*(Label + TEXT(": the holder was added")), Holder))
		{
			continue;
		}
		if (bEmptied)
		{
			// A Verse object field is non-nullable (CPF_NonNullable): its setter refuses none
			// (FObjectPropertyBase::SetObjectPropertyValue_InContainer), so a Verse field cannot be saved empty. Writing none into the field
			// directly, with the override recorded through the override manager, gives the state of a field that may be empty (one declared
			// in C++ without the flag)
			FEditPropertyChain Chain;
			Chain.AddTail(const_cast<FObjectProperty*>(DetailField));
			Chain.SetActiveMemberPropertyNode(const_cast<FObjectProperty*>(DetailField));
			Chain.SetActivePropertyNode(const_cast<FObjectProperty*>(DetailField));
			FPropertyChangedEvent Event(const_cast<FObjectProperty*>(DetailField), EPropertyChangeType::ValueSet);
			Event.SetActiveMemberProperty(const_cast<FObjectProperty*>(DetailField));
			const FPropertyChangedChainEvent ChainEvent(Chain, Event);
			FOverridableManager::Get().PreOverridePropertyChain(Holder, Chain);
			*DetailField->ContainerPtrToValuePtr<TObjectPtr<UObject>>(Holder) = nullptr;
			FOverridableManager::Get().PostOverrideProperty(Holder, ChainEvent);
			const FOverriddenPropertySet* HolderOverrides = FOverridableManager::Get().GetOverriddenProperties(Holder);
			const FOverriddenPropertyNode* DetailNode = HolderOverrides != nullptr ? HolderOverrides->GetRootOverriddenPropertyNode().FindNode(FOverriddenPropertyNodeID(DetailField)) : nullptr;
			const UObject* DetailAfterEdit = DetailField->GetObjectPropertyValue_InContainer(Holder);
			const bool bDetailEmpty = TestNull(*FString::Printf(TEXT("%s: Detail is empty after the edit (premise; holds %s)"), *Label, *GetPathNameSafe(DetailAfterEdit)), DetailAfterEdit);
			const bool bHolderHasSet = TestNotNull(*(Label + TEXT(": the holder has an override set (premise)")), HolderOverrides);
			const bool bDetailSet = TestTrue(*FString::Printf(TEXT("%s: the holder's override set records Detail as set, Replace or Add (premise; node %s, operation %d)"), *Label, DetailNode != nullptr ? TEXT("found") : TEXT("missing"), DetailNode != nullptr ? int32(DetailNode->GetOperation()) : -1), DetailNode != nullptr && (DetailNode->GetOperation() == EOverriddenPropertyOperation::Replace || DetailNode->GetOperation() == EOverriddenPropertyOperation::Add));
			if (!bDetailEmpty || !bHolderHasSet || !bDetailSet)
			{
				continue;
			}
		}

		Tests::Hooks::FSimulatedSave Save(Entity);
		Record::FComponentLevel Level;
		if (!TestTrue(*(Label + TEXT(": captured")), Write::CaptureComponentLevel(Save.GetContext(), *Holder, Level) && Level.Header.IsSet()))
		{
			continue;
		}
		TestEqual(*(Label + TEXT(": not representable only where the level saves Detail empty")), Level.bNotRepresentable, bEmptied);
		if (bEmptied)
		{
			TestFalse(*(Label + TEXT(": no entry Detail")), Level.Header->SubObjects.Contains(DetailPath));
		}
		FEntityMetaDataSavedRecord EntityRecord;
		Write::BuildEntityRecord(Save.GetContext(), *Entity, EntityRecord);
		TestEqual(*(Label + TEXT(": the record is not representable only where the level saves Detail empty")), EntityRecord.bNotRepresentable, bEmptied);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
