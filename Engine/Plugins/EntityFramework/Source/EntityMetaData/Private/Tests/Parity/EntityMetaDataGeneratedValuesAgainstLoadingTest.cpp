// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "Editor.h"
#include "Entity.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "EntityClassMetaData.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataReaders.h"
#include "EntityMetaDataStore.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Record/EntityMetaDataComponentLevelCodec.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Record/EntityMetaDataRecordFormatInternal.h"
#include "MetaData/Tests/EntityMetaDataSimulatedSave.h"
#include "MetaData/Write/EntityMetaDataCaptureComponentLevel.h"
#include "EntityWorldMetaData.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "MeshEntityComponent.h"
#include "Misc/PackageName.h"
#include "ReplicationEntityComponent.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SceneGraphUtil.h"
#include "TransformEntityComponent.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "VerseString.h"

namespace UE::EntityMetaData::Tests::GeneratedValuesAgainstLoading
{

using namespace UE::EntityMetaData::Generated;
using namespace UE::EntityMetaData::Tests::GeneratedUtils;
using namespace UE::EntityMetaData::Tests::CombinationMatrix;

static const TCHAR* const SecondMaterialClassPath = Content::Assets::SecondMaterialClassPath;
static const TCHAR* const UnrecordedAssetPath = TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial");

static void SetBool(FName InName, bool bInValue, UObject& InOutObject)
{
	const FBoolProperty* Property = CastFieldChecked<FBoolProperty>(FindByVerseName(InOutObject.GetClass(), InName));
	EditLikeDetailsPanel({ Property }, [&]() { Property->SetPropertyValue_InContainer(&InOutObject, bInValue); }, InOutObject);
}

static bool GetBoolValue(const UObject& InObject, FName InName)
{
	return CastFieldChecked<FBoolProperty>(FindByVerseName(InObject.GetClass(), InName))->GetPropertyValue_InContainer(&InObject);
}

static bool SavePackageToDisk(UPackage* InPackage, UObject* InAsset)
{
	const FString Filename = FPackageName::LongPackageNameToFilename(InPackage->GetName(), FPackageName::GetAssetPackageExtension());
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	return UPackage::SavePackage(InPackage, InAsset, *Filename, Args);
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

/** Every header entry of InComponentLevel as "path: class name [object path]", sorted, for a header that differs from loading's. */
static FString DescribeHeaderEntries(const Record::FComponentLevel& InComponentLevel)
{
	const FEntityMetaDataComponentHeader* Header = InComponentLevel.Header.GetPtrOrNull();
	if (Header == nullptr)
	{
		return TEXT("<no header>");
	}
	TArray<FString> Entries;
	for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : Header->SubObjects)
	{
		const FSoftClassPath* Class = Header->FindSubObjectClassPath(Pair.Key);
		Entries.Add(FString::Printf(TEXT("%s: %s %s [%s]%s"), *Pair.Key.ToString(), Class != nullptr ? *Class->GetAssetName() : TEXT(""), *Pair.Value.SubObjectName.ToString(), *FString::JoinBy(Pair.Value.SubObjectNameChain, TEXT("."), [](FName Name) { return Name.ToString(); }), Pair.Value.bValuesOnly ? TEXT(" valuesOnly") : TEXT("")));
	}
	Entries.Sort();
	return FString::Join(Entries, TEXT("; "));
}

static FString Describe(const FString& InLabel, const Record::FComponentLevel& InComponentLevel, const TArray<uint8>* InHeader = nullptr, const TArray<uint8>* InPayload = nullptr)
{
	FString Text = FString::Printf(TEXT("%s: header {%s}\n  payload {%s}\n  header ops %s\n  payload ops %s"), *InLabel, *Dump(InComponentLevel.Header), *Dump(InComponentLevel.Payload), *InComponentLevel.HeaderOverrides.ToDebugString(), *InComponentLevel.PayloadOverrides.ToDebugString());
	if (InHeader != nullptr && InPayload != nullptr)
	{
		Text += FString::Printf(TEXT("\n  bytes: header %d, payload %d"), InHeader->Num(), InPayload->Num());
	}
	return Text;
}

} // namespace UE::EntityMetaData::Tests::GeneratedValuesAgainstLoading

/**
 * Generated values against package loading. GVL_Prefab, a prefab derived from the truck prefab (generated in the test's own folder,
 * MakeTruckPrefab), edits mesh fields (CastShadow false, sort priority 7), Tan parameters (scalar 0.25, color G 0.1) and the translation;
 * instances of GVL_Prefab placed in a map override values:
 * - GVL_Instance: the visibility off, Tan color R 0.8, the translation (300, 0, 0);
 * - GVL_Replaced: Tan replaced by a wrapper of M_TestSecond's class with Roughness 3.5, and ReceivesDecals off;
 * - GVL_SameClass: Tan replaced by a new wrapper of the same class as the prefab's, with scalar 0.75.
 * Then GVL_Prefab changes again (sort priority 9, CastFarShadow and ReceivesDecals on, Tan scalar 0.5 and color B 0.6, translation
 * (0, 80, 0)), only the prefab is saved, and the map is loaded again from disk. For each instance and each recorded component (transform,
 * mesh), the instance's bytes written before the change, resolved over the changed prefab, must equal the reloaded component (values and
 * operations).
 *
 * GVL_MaterialPathOnly replaces Tan with a wrapper of another material class whose asset is then cleared as the details panel clears it
 * (AssetForEditor overridden to none), so the wrapper is saved with no asset path and none to inherit: loading gives the wrapper its
 * class's MaterialPath (verse::material::PostLoad, ResolveAssetPathFromMaterialPath), and the recorded path must be that one
 * (RecordLoadingRules::GetMaterialPathFallback). A wrapper made without its Verse constructor whose asset is merely left empty does not
 * reach that fallback: its override set records nothing on AssetForEditor, so the wrapper loads with its archetype's path (the class
 * default object's, which its constructor resolved). The recorded value is the empty path the package saves; resolving gives it the
 * MaterialPath (RecordLoadingRules::ApplyMaterialPathFallback).
 *
 * What no package saves, compared the same way:
 * - GVL_SetPathNoOverride assigns its Tan wrapper a path from code (AssetForEditor written, no override recorded, as SetAssetPath leaves
 *   it), which its save drops, so loading gives the prefab's path;
 * - GVL_TransientInherited: the test makes its instanced Tan wrapper transient (SetFlags) without overriding the slot. The package saves
 *   neither the wrapper nor the slot, and loading instances the prefab's wrapper in the slot; the metadata reads the prefab's wrapper too
 *   (RecordLoadingRules::IsSaved), and the record is not flagged;
 * - in a slot the level saves, loading also gives the archetype's object in place of the one the package does not save, which the record
 *   cannot name: the record is flagged not representable (FEntityMetaDataSavedRecord::bNotRepresentable), the entity's readers return
 *   Unavailable, and its mesh is compared with loading through that flag only (its levels are logged):
 *   - GVL_TransientSlot: the test creates a transient wrapper (RF_Transient) and puts it in Tan, assigning the reference as the details
 *     panel assigns one (Tan recorded as set); loading instances the prefab's wrapper in the slot;
 *   - GVL_TransientUnderNew puts a new wrapper of Tan's class in Tan, saved, whose texture subobject the test replaces by a transient one it
 *     creates: loading gives the new wrapper the texture instancing gives it from its archetype (the wrapper class's default object);
 *   - GVL_AddedMeshTransientSlot is an added mesh (saved whole) whose Tan holds a transient wrapper the test creates: loading gives Tan the
 *     class defaults' wrapper.
 * No editor workflow is known to make a wrapper or a texture transient: the test makes them transient itself, to check what the metadata
 * reads for an object the level's package does not save.
 * GVL_AddedMesh and GVL_AddedMeshSetPath are entities created in the map with a mesh component added at their level, whose levels start
 * from the class defaults: one with its wrapper untouched, one whose wrapper is given a path from code. Although a component created at its
 * level is saved whole, loading does not keep that path: Tan holds the slot's default, as the untouched wrapper does, and the record agrees
 * (the test pins it as the canary of KEB_WrapperPathFromCodeNotKept). The map's level root: its record lists no transient component, and
 * the components the metadata composes for the root are those of the reloaded root but its transient ones (the replication component the
 * runtime adds when the level's entities are added to the scene): transient objects are not part of the metadata.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedValuesAgainstLoadingTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.GeneratedValuesAgainstLoading", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataGeneratedValuesAgainstLoadingTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	// The prefab levels this test captures outside a save hold no transient object: in the tests' simulated save every object counts as saved
	// there. The instance levels and the level root, which hold transient objects, are read from the records the map's save wrote (only a
	// save knows what it writes).
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save;
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::GeneratedValuesAgainstLoading;

	if (!UE::EntityMetaData::Tests::Content::HasTruckContentPlugins(*this))
	{
		return true;
	}
	ON_SCOPE_EXIT
	{
		UEditorLoadingAndSavingUtils::NewBlankMap(false);
	};

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("GeneratedAgainstLoading"));
	const FString Folder = TestContent.GetPackagePath();
	const UEntityPrefab* BasePrefab = UE::EntityMetaData::Tests::Content::MakeTruckPrefab(*this, Folder);
	const UClass* SecondMaterialClass = LoadObject<UClass>(nullptr, SecondMaterialClassPath);
	UTEST_NOT_NULL("The truck prefab", BasePrefab);
	UTEST_NOT_NULL("The second material class (M_TestSecond, VerseContent)", SecondMaterialClass);
	// Part of prefab names, which must be Verse identifiers: the short form's "-" is not allowed
	const FString RunId = FGuid::NewGuid().ToString(EGuidFormats::Short).Left(8).Replace(TEXT("-"), TEXT("_"));

	// Derived prefab: mesh fields, a Tan parameter and the translation on its template components
	UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(BasePrefab->GeneratedClass), *FString::Printf(TEXT("GVL_Prefab_%s"), *RunId), Folder / FString::Printf(TEXT("GVL_Prefab_%s"), *RunId));
	if (!TestNotNull(TEXT("Prefab created"), Prefab) || !TestNotNull(TEXT("Prefab's generated class"), Prefab->GeneratedClass.Get()))
	{
		return false;
	}
	auto PrefabRoot = [Prefab]() { return Cast<verse::entity>(Prefab->GeneratedClass->GetDefaultObject()); };
	{
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*PrefabRoot());
		verse::transform_component* Transform = FindComponent<verse::transform_component>(*PrefabRoot());
		if (!TestNotNull(TEXT("Prefab mesh"), Mesh) || !TestNotNull(TEXT("Prefab transform"), Transform))
		{
			return false;
		}
		SetBool("CastShadow", false, *Mesh);
		SetInt64("TranslucencySortPriority", 7, *Mesh);
		SetDouble("MyScalarParam", 0.25, *SlotWrapper(*Mesh, "Tan"));
		SetStructMember("MyColorParam", "G", 0.1, *SlotWrapper(*Mesh, "Tan"));
		SetLocalTranslation(FVector(0.0, 50.0, 0.0), *Transform);
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
	}

	// Map, two instances
	// Saved under its name first, so that the save below is not a first save under a new name, which saves a copy of the world
	const FString MapPath = Folder / FString::Printf(TEXT("GVL_Map_%s"), *RunId);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(false);
	TestTrue(TEXT("Empty map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	// The name of an entity placed under the level root; None when it could not be placed, which fails the test
	auto PlaceEntity = [this, LevelRoot](UClass* Class, const TCHAR* Name)
	{
		verse::entity* Entity = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Class)).SetEntityName(Name));
		return TestNotNull(*FString::Printf(TEXT("%s placed"), Name), Entity) ? Entity->GetFName() : FName();
	};
	const FName InstanceName = PlaceEntity(Prefab->GeneratedClass, TEXT("GVL_Instance"));
	const FName ReplacedName = PlaceEntity(Prefab->GeneratedClass, TEXT("GVL_Replaced"));
	const FName SameClassName = PlaceEntity(Prefab->GeneratedClass, TEXT("GVL_SameClass"));
	const FName PathOnlyName = PlaceEntity(Prefab->GeneratedClass, TEXT("GVL_MaterialPathOnly"));
	if (InstanceName.IsNone() || ReplacedName.IsNone() || SameClassName.IsNone() || PathOnlyName.IsNone())
	{
		return false;
	}
	{
		verse::entity* Instance = FindInLevel(World, InstanceName);
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*Instance);
		SetBool("VisibleInternal", false, *Mesh);
		SetStructMember("MyColorParam", "R", 0.8, *SlotWrapper(*Mesh, "Tan"));
		SetLocalTranslation(FVector(300.0, 0.0, 0.0), *FindComponent<verse::transform_component>(*Instance));
	}
	{
		verse::entity* Replaced = FindInLevel(World, ReplacedName);
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*Replaced);
		const FObjectProperty* TanSlot = CastFieldChecked<FObjectProperty>(FindByVerseName(Mesh->GetClass(), "Tan"));
		UObject* NewWrapper = NewObject<UObject>(Mesh, SecondMaterialClass, NAME_None, RF_Transactional);
		EditLikeDetailsPanel({ TanSlot }, [&]() { TanSlot->SetObjectPropertyValue_InContainer(Mesh, NewWrapper); }, *Mesh);
		SetDouble("Roughness", 3.5, *NewWrapper);
		SetBool("ReceivesDecals", false, *Mesh);
	}
	{
		// A new wrapper of the same class as P's: whether loading starts it from P's wrapper or from its class's defaults is what this checks
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*FindInLevel(World, SameClassName));
		const FObjectProperty* TanSlot = CastFieldChecked<FObjectProperty>(FindByVerseName(Mesh->GetClass(), "Tan"));
		UObject* NewWrapper = NewObject<UObject>(Mesh, SlotWrapper(*Mesh, "Tan")->GetClass(), NAME_None, RF_Transactional);
		EditLikeDetailsPanel({ TanSlot }, [&]() { TanSlot->SetObjectPropertyValue_InContainer(Mesh, NewWrapper); }, *Mesh);
		SetDouble("MyScalarParam", 0.75, *NewWrapper);
	}
	FString PathOnlyExpected;
	{
		// A new wrapper whose asset is cleared in the details panel: saved with no asset path, the clearing recorded as its override
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*FindInLevel(World, PathOnlyName));
		const FObjectProperty* TanSlot = CastFieldChecked<FObjectProperty>(FindByVerseName(Mesh->GetClass(), "Tan"));
		verse::material* NewWrapper = CastChecked<verse::material>(NewObject<UObject>(Mesh, SecondMaterialClass, NAME_None, RF_Transactional));
		EditLikeDetailsPanel({ TanSlot }, [&]() { TanSlot->SetObjectPropertyValue_InContainer(Mesh, NewWrapper); }, *Mesh);
		// Cleared as the details panel clears a value of a slot's wrapper: through the mesh component that shows it, which tears the
		// entity down for the edit (a direct asset path change under a live mesh's material snapshot is an engine ensure)
		const FProperty* AssetForEditor = UE::EntityMetaData::Tests::Utils::FindWrapperAssetPathProperty();
		EditLikeDetailsPanel({ TanSlot, AssetForEditor }, [&]()
		{
			NewWrapper->SetAssetPath(FString());
		}, *Mesh);
		PathOnlyExpected = VerseStringToFString(NewWrapper->MaterialPath.Get());
		AddInfo(FString::Printf(TEXT("GVL_MaterialPathOnly: the new wrapper has asset path '%s', its class's MaterialPath '%s'."), *UE::EntityMetaData::Tests::Utils::GetWrapperAssetPath(*NewWrapper).ToString(), *PathOnlyExpected));
		TestFalse(TEXT("GVL_MaterialPathOnly: the wrapper's class has a MaterialPath"), PathOnlyExpected.IsEmpty());
		TestTrue(TEXT("GVL_MaterialPathOnly: the new wrapper has no asset path of its own"), UE::EntityMetaData::Tests::Utils::GetWrapperAssetPath(*NewWrapper).IsNull());
	}
	const FName SetPathName = PlaceEntity(Prefab->GeneratedClass, TEXT("GVL_SetPathNoOverride"));
	const FName TransientSlotName = PlaceEntity(Prefab->GeneratedClass, TEXT("GVL_TransientSlot"));
	const FName TransientInheritedName = PlaceEntity(Prefab->GeneratedClass, TEXT("GVL_TransientInherited"));
	const FName TransientUnderNewName = PlaceEntity(Prefab->GeneratedClass, TEXT("GVL_TransientUnderNew"));
	if (SetPathName.IsNone() || TransientSlotName.IsNone() || TransientInheritedName.IsNone() || TransientUnderNewName.IsNone())
	{
		return false;
	}
	FString PrefabTanPath;
	{
		// A path assigned from code with no override recorded (AssetForEditor written through its property, as tools do; SetAssetPath records
		// none either, and here would change the path under the mesh's render state): the save writes the overridden properties only
		UVerseAssetPtr* Tan = CastChecked<UVerseAssetPtr>(SlotWrapper(*FindComponent<verse::mesh_component>(*FindInLevel(World, SetPathName)), "Tan"));
		PrefabTanPath = UE::EntityMetaData::Tests::Utils::GetWrapperAssetPath(*Tan).ToString();
		TestTrue(TEXT("GVL_SetPathNoOverride: the path is written in the wrapper's asset path property"), UE::EntityMetaData::Tests::Utils::WriteWrapperAssetPathProperty(FSoftObjectPath(UnrecordedAssetPath), *Tan));
		TestNotEqual(TEXT("GVL_SetPathNoOverride: the wrapper holds the assigned path in memory"), UE::EntityMetaData::Tests::Utils::GetWrapperAssetPath(*Tan).ToString(), PrefabTanPath);
	}
	{
		// A wrapper the test makes transient (RF_Transient), put in the slot the way the details panel assigns a reference: the reference is
		// saved, as null
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*FindInLevel(World, TransientSlotName));
		const FObjectProperty* TanSlot = CastFieldChecked<FObjectProperty>(FindByVerseName(Mesh->GetClass(), "Tan"));
		UObject* NewWrapper = NewObject<UObject>(Mesh, SecondMaterialClass, NAME_None, RF_Transactional | RF_Transient);
		EditLikeDetailsPanel({ TanSlot }, [&]() { TanSlot->SetObjectPropertyValue_InContainer(Mesh, NewWrapper); }, *Mesh);
		SetDouble("Roughness", 2.5, *NewWrapper);
	}
	{
		// The instanced wrapper the test makes transient (SetFlags), the slot not overridden: the save writes neither the wrapper nor the reference
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*FindInLevel(World, TransientInheritedName));
		UObject* Tan = SlotWrapper(*Mesh, "Tan");
		SetStructMember("MyColorParam", "R", 0.3, *Tan);
		Tan->SetFlags(RF_Transient);
	}
	{
		// A new wrapper saved in Tan, its texture subobject replaced by a texture the test makes transient (RF_Transient), assigned the way
		// the details panel assigns a reference: the save writes the wrapper and its reference to the texture, as null
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*FindInLevel(World, TransientUnderNewName));
		const FObjectProperty* TanSlot = CastFieldChecked<FObjectProperty>(FindByVerseName(Mesh->GetClass(), "Tan"));
		UObject* NewWrapper = NewObject<UObject>(Mesh, SlotWrapper(*Mesh, "Tan")->GetClass(), NAME_None, RF_Transactional);
		EditLikeDetailsPanel({ TanSlot }, [&]() { TanSlot->SetObjectPropertyValue_InContainer(Mesh, NewWrapper); }, *Mesh);
		SetDouble("MyScalarParam", 0.65, *NewWrapper);
		const FObjectProperty* TextureField = CastField<FObjectProperty>(FindByVerseName(NewWrapper->GetClass(), "MyTextureParam"));
		UObject* Texture = TextureField != nullptr ? TextureField->GetObjectPropertyValue_InContainer(NewWrapper) : nullptr;
		if (TestNotNull(TEXT("GVL_TransientUnderNew: the new wrapper holds a texture subobject"), Texture))
		{
			UObject* NewTexture = NewObject<UObject>(NewWrapper, Texture->GetClass(), NAME_None, RF_Transactional | RF_Transient);
			EditLikeDetailsPanel({ TextureField }, [&]() { TextureField->SetObjectPropertyValue_InContainer(NewWrapper, NewTexture); }, *NewWrapper);
		}
	}
	// Entities created in the map with a mesh component added at their level: their levels start from the class defaults
	const UClass* MeshClass = FindComponent<verse::mesh_component>(*Cast<verse::entity>(BasePrefab->GeneratedClass->GetDefaultObject()))->GetClass();
	const FName AddedMeshName = PlaceEntity(verse::entity::StaticClass(), TEXT("GVL_AddedMesh"));
	const FName AddedMeshSetPathName = PlaceEntity(verse::entity::StaticClass(), TEXT("GVL_AddedMeshSetPath"));
	const FName AddedMeshTransientSlotName = PlaceEntity(verse::entity::StaticClass(), TEXT("GVL_AddedMeshTransientSlot"));
	if (AddedMeshName.IsNone() || AddedMeshSetPathName.IsNone() || AddedMeshTransientSlotName.IsNone())
	{
		return false;
	}
	for (const FName Name : { AddedMeshName, AddedMeshSetPathName, AddedMeshTransientSlotName })
	{
		TestNotNull(*FString::Printf(TEXT("%s: mesh component added"), *Name.ToString()), UE::SceneGraphAPI::CreateComponent(FindInLevel(World, Name), const_cast<UClass*>(MeshClass)));
	}
	if (verse::mesh_component* AddedMesh = FindComponent<verse::mesh_component>(*FindInLevel(World, AddedMeshSetPathName)))
	{
		TestTrue(TEXT("GVL_AddedMeshSetPath: the path is written in the wrapper's asset path property"), UE::EntityMetaData::Tests::Utils::WriteWrapperAssetPathProperty(FSoftObjectPath(UnrecordedAssetPath), *CastChecked<UVerseAssetPtr>(SlotWrapper(*AddedMesh, "Tan"))));
	}
	if (verse::mesh_component* AddedMesh = FindComponent<verse::mesh_component>(*FindInLevel(World, AddedMeshTransientSlotName)))
	{
		// A wrapper the test makes transient (RF_Transient) in the slot of a component saved whole: the save writes the reference as null
		const FObjectProperty* TanSlot = CastFieldChecked<FObjectProperty>(FindByVerseName(AddedMesh->GetClass(), "Tan"));
		UObject* NewWrapper = NewObject<UObject>(AddedMesh, SecondMaterialClass, NAME_None, RF_Transactional | RF_Transient);
		EditLikeDetailsPanel({ TanSlot }, [&]() { TanSlot->SetObjectPropertyValue_InContainer(AddedMesh, NewWrapper); }, *AddedMesh);
		SetDouble("Roughness", 1.5, *NewWrapper);
	}
	// Each recorded component at each level: class defaults, base prefab, derived prefab captured here; the instances' levels are the bytes
	// the map's save writes below, before the prefab's save (the instanced wrapper made transient above is no longer transient once the prefab
	// is saved too, as measured)
	struct FComponentLevels
	{
		const UClass* Class = nullptr;
		UE::EntityMetaData::Record::FComponentLevel Defaults;
		UE::EntityMetaData::Record::FComponentLevel DecodedBaseLevel;
		TMap<FName, FTestLevelBytes> InstanceBytes;
		/** The name of each instance's component, under which its saved record lists it. */
		TMap<FName, FName> InstanceComponentNames;
	};
	auto GetComponent = [](const verse::entity& Entity, bool bMesh) -> verse::component*
	{
		return bMesh ? static_cast<verse::component*>(FindComponent<verse::mesh_component>(Entity)) : static_cast<verse::component*>(FindComponent<verse::transform_component>(Entity));
	};
	// OutExportClasses: the classes of the objects Live's package saves, taken when it is captured, what reading the saved level needs
	auto CaptureAndSave = [this, &Save](const verse::component& Live, const UE::EntityMetaData::Record::FComponentLevel& Parent, UE::EntityMetaData::Tests::GeneratedUtils::FTestLevelBytes& Out, UE::EntityMetaData::Record::FComponentLevel* OutComponentLevel = nullptr, FEntityMetaDataExportClasses* OutExportClasses = nullptr)
	{
		UE::EntityMetaData::Record::FComponentLevel Level;
		Out = FTestLevelBytes();
		UE::EntityMetaData::Record::FRecordTables Tables = Out.WriteTables();
		const bool bOk = UE::EntityMetaData::Write::CaptureComponentLevel(Save.GetContext(), Live, Level) && UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*Live.GetClass(), Parent, Level, Tables, Out.Header, Out.Payload);
		TestTrue(*FString::Printf(TEXT("%s captured and saved"), *Live.GetPathName()), bOk);
		if (OutComponentLevel != nullptr)
		{
			*OutComponentLevel = MoveTemp(Level);
		}
		if (OutExportClasses != nullptr)
		{
			*OutExportClasses = FEntityMetaDataExportClasses();
			UE::EntityMetaData::Record::CollectLiveExportClasses(Save.GetContext(), Live, *OutExportClasses);
		}
		return bOk;
	};
	const verse::entity* BaseRoot = Cast<verse::entity>(BasePrefab->GeneratedClass->GetDefaultObject());
	FComponentLevels Components[2];
	for (int32 Index = 0; Index < 2; ++Index)
	{
		const bool bMesh = Index == 1;
		FComponentLevels& Levels = Components[Index];
		const verse::component& Base = *GetComponent(*BaseRoot, bMesh);
		Levels.Class = Base.GetClass();
		FTestLevelBytes Bytes;
		UE::EntityMetaData::Record::FComponentLevel BaseLevel;
		FEntityMetaDataExportClasses BaseClasses;
		if (!TestTrue(TEXT("Defaults"), MakeDefaultsLevel(*Levels.Class, Levels.Defaults)) || !CaptureAndSave(Base, Levels.Defaults, Bytes, &BaseLevel, &BaseClasses) || !TestTrue(TEXT("Base resolved"), DecodeComponentLevel(*Levels.Class, Bytes.Header, Bytes.Payload, Levels.Defaults, BaseClasses, Base.GetFName(), UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, Bytes.ReadTables(), Levels.DecodedBaseLevel)))
		{
			return false;
		}
		UE::EntityMetaData::Record::FComponentLevel PrefabLevel;
		UE::EntityMetaData::Record::FComponentLevel DecodedPrefabLevel;
		FEntityMetaDataExportClasses PrefabClasses;
		const verse::component& PrefabComponent = *GetComponent(*PrefabRoot(), bMesh);
		if (!CaptureAndSave(PrefabComponent, Levels.DecodedBaseLevel, Bytes, &PrefabLevel, &PrefabClasses) || !TestTrue(TEXT("Prefab resolved"), DecodeComponentLevel(*Levels.Class, Bytes.Header, Bytes.Payload, Levels.DecodedBaseLevel, PrefabClasses, PrefabComponent.GetFName(), UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, Bytes.ReadTables(), DecodedPrefabLevel)))
		{
			return false;
		}
		UE_LOGF(LogTemp, Display, "[GeneratedAgainstLoading] %ls", *Describe(FString::Printf(TEXT("%s prefab"), *Levels.Class->GetName()), PrefabLevel, &Bytes.Header, &Bytes.Payload));
		for (FName Name : { InstanceName, ReplacedName, SameClassName, PathOnlyName, SetPathName, TransientSlotName, TransientInheritedName, TransientUnderNewName })
		{
			Levels.InstanceComponentNames.Add(Name, GetComponent(*FindInLevel(World, Name), bMesh)->GetFName());
		}
	}
	TMap<FName, FName> AddedComponentNames;
	for (FName Name : { AddedMeshName, AddedMeshSetPathName, AddedMeshTransientSlotName })
	{
		const verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*FindInLevel(World, Name));
		if (TestNotNull(*FString::Printf(TEXT("%s: added mesh"), *Name.ToString()), Mesh))
		{
			AddedComponentNames.Add(Name, Mesh->GetFName());
		}
	}
	TArray<FName> LiveRootTransients;
	for (TNonNullPtr<verse::component> Component : LevelRoot->GetComponents())
	{
		if (Component->HasAnyFlags(RF_Transient))
		{
			AddInfo(FString::Printf(TEXT("Level root: live transient component '%s' (%s)."), *Component->GetName(), *Component->GetClass()->GetName()));
			LiveRootTransients.Add(Component->GetFName());
		}
	}

	// The map is saved before GVL_Prefab, whose metadata is not on disk yet: the world metadata's compose at the map's save reports each of
	// the 8 instances of GVL_Prefab and the 2 entities of the truck's template under it not usable (BaseUnavailable, 24). The records the
	// metadata cannot represent (the transient slots) are reported not usable (NotRepresentable) at each compose that reads them:
	// GVL_AddedMeshTransientSlot at the map's save, GVL_TransientSlot and GVL_TransientUnderNew at each of the prefab's 2 saves (4), and the
	// 3 of them when the map is loaded again (8 in all)
	AddExpectedMessagePlain(TEXT("is not usable: BaseUnavailable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 24);
	AddExpectedMessagePlain(TEXT("is not usable: NotRepresentable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 8);
	TestTrue(TEXT("Map saved"), UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();

	// The records the map's save wrote, as the world metadata committed them: each entity's own record, decoded over the components of its
	// archetype, which loading pairs its components with (the prefab is saved after the map: its metadata cannot be read yet), gives the
	// bytes of each of its components the save wrote an entry for
	TMap<FName, FEntityMetaDataSavedRecord> SavedRecords;
	TMap<FName, UE::EntityMetaData::Tests::GeneratedUtils::FTestLevelBytes> AddedBytes;
	{
		UEntityWorldMetaData* SavedWorldMetaData = UEntityWorldMetaData::Get(World);
		if (!TestNotNull(TEXT("World metadata of the saved map"), SavedWorldMetaData))
		{
			return false;
		}
		const UE::EntityMetaData::FEntityMetaDataStore& Store = SavedWorldMetaData->GetStore();
		auto ReadSaved = [this, &Store, &SavedRecords](FName EntityName, const verse::entity& Live, TMap<FName, FEntityMetaDataSavedComponentLevel>& OutComponents) -> bool
		{
			const FSoftObjectPath EntityPath(&Live);
			const UE::EntityMetaData::FEntityMetaDataId Id = Store.FindEntity(EntityPath);
			const FEntityMetaDataSavedRecord* LevelRecord = Id.IsSet() ? Store.FindMetadata<FEntityMetaDataSavedRecord>(Id) : nullptr;
			if (!TestNotNull(*FString::Printf(TEXT("'%s': the map's save wrote its record"), *EntityPath.ToString()), LevelRecord))
			{
				return false;
			}
			TArray<FName> ArchetypeNames;
			if (const verse::entity* Archetype = Cast<verse::entity>(Live.GetArchetype()))
			{
				for (TNonNullPtr<verse::component> Component : Archetype->GetComponents())
				{
					ArchetypeNames.Add(Component->GetFName());
				}
			}
			FEntityMetaDataSavedComponentLevelMap Map;
			TMap<FName, EOverriddenPropertyOperation> Operations;
			if (!TestTrue(*FString::Printf(TEXT("'%s': its saved record's components are readable"), *EntityPath.ToString()), UE::EntityMetaData::Record::DecodeComponentsDelta(*LevelRecord, ArchetypeNames, Map, Operations)))
			{
				return false;
			}
			for (const TPair<FName, EOverriddenPropertyOperation>& Operation : Operations)
			{
				if (const FEntityMetaDataSavedComponentLevel* Entry = Map.Components.Find(Operation.Key))
				{
					OutComponents.Add(Operation.Key, *Entry);
				}
			}
			SavedRecords.Add(EntityName, *LevelRecord);
			return true;
		};
		auto ToBytes = [](const FEntityMetaDataSavedRecord& Record, const FEntityMetaDataSavedComponentLevel& Entry)
		{
			FTestLevelBytes Bytes;
			Bytes.Header = Entry.Header.Bytes;
			Bytes.Payload = Entry.Payload.Bytes;
			Bytes.NameTable = Record.NameTable;
			Bytes.AssetPathTable = Record.AssetPathTable;
			return Bytes;
		};
		for (FName Name : { InstanceName, ReplacedName, SameClassName, PathOnlyName, SetPathName, TransientSlotName, TransientInheritedName, TransientUnderNewName })
		{
			TMap<FName, FEntityMetaDataSavedComponentLevel> Saved;
			if (ReadSaved(Name, *FindInLevel(World, Name), Saved))
			{
				for (FComponentLevels& Levels : Components)
				{
					// A component the instance left as its prefab has it has no entry: it inherits its prefab level as it is (InstanceBytes holds
					// none)
					if (const FEntityMetaDataSavedComponentLevel* Entry = Saved.Find(Levels.InstanceComponentNames[Name]))
					{
						Levels.InstanceBytes.Add(Name, ToBytes(SavedRecords[Name], *Entry));
					}
				}
			}
		}
		for (const TPair<FName, FName>& Added : AddedComponentNames)
		{
			TMap<FName, FEntityMetaDataSavedComponentLevel> Saved;
			if (ReadSaved(Added.Key, *FindInLevel(World, Added.Key), Saved))
			{
				if (const FEntityMetaDataSavedComponentLevel* Entry = Saved.Find(Added.Value))
				{
					AddedBytes.Add(Added.Key, ToBytes(SavedRecords[Added.Key], *Entry));
				}
			}
		}
		// The level root's saved record: no transient component, which its package does not save
		TMap<FName, FEntityMetaDataSavedComponentLevel> RootSaved;
		if (ReadSaved(NAME_None, *LevelRoot, RootSaved))
		{
			for (const FName Transient : LiveRootTransients)
			{
				TestFalse(*FString::Printf(TEXT("Level root: the record does not list the transient component '%s'"), *Transient.ToString()), RootSaved.Contains(Transient));
			}
		}
	}
	TestTrue(TEXT("Prefab saved"), SavePackageToDisk(Prefab->GetPackage(), Prefab));
	World = GEditor->GetEditorWorldContext().World();

	// The prefab changes: fields the instances did not override and fields they did
	{
		verse::mesh_component* Mesh = FindComponent<verse::mesh_component>(*PrefabRoot());
		SetInt64("TranslucencySortPriority", 9, *Mesh);
		SetBool("CastFarShadow", true, *Mesh);
		SetBool("ReceivesDecals", true, *Mesh);
		SetDouble("MyScalarParam", 0.5, *SlotWrapper(*Mesh, "Tan"));
		SetStructMember("MyColorParam", "B", 0.6, *SlotWrapper(*Mesh, "Tan"));
		SetLocalTranslation(FVector(0.0, 80.0, 0.0), *FindComponent<verse::transform_component>(*PrefabRoot()));
		FKismetEditorUtilities::CompileBlueprint(Prefab, EBlueprintCompileOptions::SkipSave);
		TestTrue(TEXT("Prefab saved again"), SavePackageToDisk(Prefab->GetPackage(), Prefab));
	}

	// Load the map again from disk
	TWeakObjectPtr<verse::entity> OldInstance = FindInLevel(GEditor->GetEditorWorldContext().World(), InstanceName);
	UEditorLoadingAndSavingUtils::NewBlankMap(false);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TestFalse(TEXT("Old instance collected"), OldInstance.IsValid());
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	if (!TestNotNull(TEXT("Map loaded again"), World))
	{
		return false;
	}

	for (int32 Index = 0; Index < 2; ++Index)
	{
		const bool bMesh = Index == 1;
		FComponentLevels& Levels = Components[Index];
		FTestLevelBytes PrefabBytes;
		UE::EntityMetaData::Record::FComponentLevel NewPrefab;
		UE::EntityMetaData::Record::FComponentLevel DecodedPrefabLevel;
		FEntityMetaDataExportClasses NewPrefabClasses;
		const verse::component& PrefabComponent = *GetComponent(*PrefabRoot(), bMesh);
		if (!CaptureAndSave(PrefabComponent, Levels.DecodedBaseLevel, PrefabBytes, &NewPrefab, &NewPrefabClasses) || !TestTrue(TEXT("New prefab resolved"), DecodeComponentLevel(*Levels.Class, PrefabBytes.Header, PrefabBytes.Payload, Levels.DecodedBaseLevel, NewPrefabClasses, PrefabComponent.GetFName(), UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, PrefabBytes.ReadTables(), DecodedPrefabLevel)))
		{
			continue;
		}
		TestEqual(*FString::Printf(TEXT("%s: the new prefab resolves to its live values"), *Levels.Class->GetName()), FString::Join(DifferingLeaves(DecodedPrefabLevel.Payload, NewPrefab.Payload), TEXT(", ")), FString());
		for (FName Name : { InstanceName, ReplacedName, SameClassName, PathOnlyName, SetPathName, TransientSlotName, TransientInheritedName, TransientUnderNewName })
		{
			verse::entity* Loaded = FindInLevel(World, Name);
			if (!TestNotNull(*FString::Printf(TEXT("%s loaded"), *Name.ToString()), Loaded))
			{
				continue;
			}
			const FString Label = FString::Printf(TEXT("%s %s"), *Levels.Class->GetName(), *Name.ToString());
			UE::EntityMetaData::Record::FComponentLevel Live;
			UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
			// A component the map's save wrote no entry for inherits its prefab level as it is: read as a level of the prefab's values with no
			// operation of its own, written over the prefab's
			FTestLevelBytes Unchanged;
			if (!Levels.InstanceBytes.Contains(Name))
			{
				UE::EntityMetaData::Record::FComponentLevel NoOperations;
				NoOperations.Header = DecodedPrefabLevel.Header;
				NoOperations.Payload = DecodedPrefabLevel.Payload;
				UE::EntityMetaData::Record::FRecordTables UnchangedTables = Unchanged.WriteTables();
				TestTrue(*(Label + TEXT(": a level that changes nothing written")), UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*Levels.Class, DecodedPrefabLevel, NoOperations, UnchangedTables, Unchanged.Header, Unchanged.Payload));
			}
			const FTestLevelBytes* Bytes = Levels.InstanceBytes.Contains(Name) ? &Levels.InstanceBytes[Name] : &Unchanged;
			// The instance's saved record, read from the map's file (ReadSaved): none when that read failed
			const auto* Saved = SavedRecords.Find(Name);
			if (!TestNotNull(*(Label + TEXT(": the instance's saved record was read")), Saved))
			{
				continue;
			}
			// A slot the level saves holding an object the package does not save: the record is flagged, and its mesh compared through the flag
			if (bMesh && (Name == TransientSlotName || Name == TransientUnderNewName))
			{
				TestTrue(*(Label + TEXT(": the record is not representable (a slot the level saves holds an object its package does not save)")), Saved->bNotRepresentable);
				continue;
			}
			if (Name == TransientInheritedName)
			{
				TestFalse(*(Label + TEXT(": the record is not flagged (the level does not save the slot holding the transient wrapper)")), Saved->bNotRepresentable);
			}
			verse::component* LoadedComponent = GetComponent(*Loaded, bMesh);
			if (!TestNotNull(*(Label + TEXT(": the loaded instance has the component")), LoadedComponent) || !TestTrue(*(Label + TEXT(": loaded component captured")), UE::EntityMetaData::Write::CaptureComponentLevel(Save.GetContext(), *LoadedComponent, Live)) || !TestTrue(*(Label + TEXT(": resolved")), DecodeComponentLevel(*Levels.Class, Bytes->Header, Bytes->Payload, DecodedPrefabLevel, Saved->Decoded.ExportClasses.Get(FEntityMetaDataExportClasses()), Levels.InstanceComponentNames[Name], UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, Bytes->ReadTables(), DecodedLevel)))
			{
				continue;
			}
			// The header operations a level's delta writes are completed against the parent level when it is saved (Remove for the paths the
			// parent level has and the level lacks): the loaded component's capture is completed the same way before it is compared
			FTestLevelBytes LiveBytes;
			UE::EntityMetaData::Record::FRecordTables LiveTables = LiveBytes.WriteTables();
			TestTrue(*(Label + TEXT(": loaded component saved over the new prefab")), UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*Levels.Class, DecodedPrefabLevel, Live, LiveTables, LiveBytes.Header, LiveBytes.Payload));
			UE_LOGF(LogTemp, Display, "[GeneratedAgainstLoading] %ls", *Describe(Label + TEXT(" as loaded"), Live));
			UE_LOGF(LogTemp, Display, "[GeneratedAgainstLoading] %ls", *Describe(Label + TEXT(" resolved"), DecodedLevel));
			TestEqual(*(Label + TEXT(": values match loading")), FString::Join(DifferingLeaves(DecodedLevel.Payload, Live.Payload), TEXT(", ")), FString());
			if (!TestEqual(*(Label + TEXT(": header matches loading")), FString::Join(DifferingLeaves(DecodedLevel.Header, Live.Header), TEXT(", ")), FString()))
			{
				AddInfo(FString::Printf(TEXT("%s: header as loaded {%s}"), *Label, *DescribeHeaderEntries(Live)));
				AddInfo(FString::Printf(TEXT("%s: header resolved {%s}"), *Label, *DescribeHeaderEntries(DecodedLevel)));
			}
			TestTrue(*(Label + TEXT(": payload operations match loading")), AreOperationsEqual(DecodedLevel.PayloadOverrides, Live.PayloadOverrides));
			TestTrue(*(Label + TEXT(": header operations match loading")), AreOperationsEqual(DecodedLevel.HeaderOverrides, Live.HeaderOverrides));
			// The path the reloaded wrapper holds itself, as loading set it, against the recorded one (the capture above mirrors loading too)
			if (bMesh && Name == PathOnlyName)
			{
				const UVerseAssetPtr* LoadedTan = Cast<UVerseAssetPtr>(SlotWrapper(*FindComponent<verse::mesh_component>(*Loaded), "Tan"));
				const FSoftObjectPtr* Recorded = FindValueByVersePath<FSoftObjectPtr, FSoftObjectProperty>(DecodedLevel.Payload, { FName(TEXT("Tan")), GetAssetPathFieldName() });
				const FString LoadedPath = LoadedTan != nullptr ? UE::EntityMetaData::Tests::Utils::GetWrapperAssetPath(*LoadedTan).ToString() : FString();
				AddInfo(FString::Printf(TEXT("GVL_MaterialPathOnly: loading gives Tan the asset path '%s'; the record holds '%s'."), *LoadedPath, Recorded != nullptr ? *Recorded->ToString() : TEXT("<none>")));
				TestEqual(TEXT("Loading: a wrapper saved without an asset path takes its class's MaterialPath"), LoadedPath, PathOnlyExpected);
				TestEqual(TEXT("GVL_MaterialPathOnly: the recorded asset path is the one loading gives"), Recorded != nullptr ? Recorded->ToString() : FString(), LoadedPath);
			}
		}
	}

	// The added meshes against loading: resolved over the class defaults, as the loaded components start from them
	// The asset path loading gives Tan of GVL_AddedMesh, whose wrapper is untouched: the slot's default, which GVL_AddedMeshSetPath is compared
	// with (GVL_AddedMesh comes first in the loop)
	FString UntouchedAddedMeshPath;
	for (FName Name : { AddedMeshName, AddedMeshSetPathName, AddedMeshTransientSlotName })
	{
		const verse::entity* Loaded = FindInLevel(World, Name);
		const verse::mesh_component* Mesh = Loaded != nullptr ? FindComponent<verse::mesh_component>(*Loaded) : nullptr;
		const FTestLevelBytes* Bytes = AddedBytes.Find(Name);
		UE::EntityMetaData::Record::FComponentLevel Live;
		UE::EntityMetaData::Record::FComponentLevel DecodedLevel;
		const FString Label = FString::Printf(TEXT("added mesh %s"), *Name.ToString());
		// The entity's saved record, read from the map's file (ReadSaved): none when that read failed
		const auto* Saved = SavedRecords.Find(Name);
		if (Name == AddedMeshTransientSlotName)
		{
			// A component saved whole whose slot holds an object the package does not save: the record is flagged, and the mesh compared through
			// the flag
			TestTrue(*(Label + TEXT(": the record is not representable (a slot of a component saved whole holds an object its package does not save)")), Saved != nullptr && Saved->bNotRepresentable);
			continue;
		}
		if (!TestNotNull(*(Label + TEXT(": loaded")), Mesh) || !TestNotNull(*(Label + TEXT(": the level the map's save wrote")), Bytes) || !TestNotNull(*(Label + TEXT(": the saved record was read")), Saved) || !TestTrue(*(Label + TEXT(": loaded component captured")), UE::EntityMetaData::Write::CaptureComponentLevel(Save.GetContext(), *Mesh, Live)) || !TestTrue(*(Label + TEXT(": resolved")), DecodeComponentLevel(*Components[1].Class, Bytes->Header, Bytes->Payload, Components[1].Defaults, Saved->Decoded.ExportClasses.Get(FEntityMetaDataExportClasses()), AddedComponentNames.FindChecked(Name), UE::EntityMetaData::Record::EInheritedSubObjectClasses::FromParentLevel, Bytes->ReadTables(), DecodedLevel)))
		{
			continue;
		}
		UE_LOGF(LogTemp, Display, "[GeneratedAgainstLoading] %ls", *Describe(Label + TEXT(" as loaded"), Live));
		UE_LOGF(LogTemp, Display, "[GeneratedAgainstLoading] %ls", *Describe(Label + TEXT(" resolved"), DecodedLevel));
		TestEqual(*(Label + TEXT(": values match loading")), FString::Join(DifferingLeaves(DecodedLevel.Payload, Live.Payload), TEXT(", ")), FString());
		if (!TestEqual(*(Label + TEXT(": header matches loading")), FString::Join(DifferingLeaves(DecodedLevel.Header, Live.Header), TEXT(", ")), FString()))
		{
			AddInfo(FString::Printf(TEXT("%s: header as loaded {%s}"), *Label, *DescribeHeaderEntries(Live)));
			AddInfo(FString::Printf(TEXT("%s: header resolved {%s}"), *Label, *DescribeHeaderEntries(DecodedLevel)));
		}
		const UVerseAssetPtr* LoadedTan = Cast<UVerseAssetPtr>(SlotWrapper(*Mesh, "Tan"));
		const FSoftObjectPtr* Recorded = FindValueByVersePath<FSoftObjectPtr, FSoftObjectProperty>(DecodedLevel.Payload, { FName(TEXT("Tan")), GetAssetPathFieldName() });
		const FString LoadedPath = LoadedTan != nullptr ? UE::EntityMetaData::Tests::Utils::GetWrapperAssetPath(*LoadedTan).ToString() : FString();
		AddInfo(FString::Printf(TEXT("%s: loading gives Tan the asset path '%s'; the record resolves '%s'."), *Label, *LoadedPath, Recorded != nullptr ? *Recorded->ToString() : TEXT("<none>")));
		TestEqual(*(Label + TEXT(": the resolved asset path is the one loading gives")), Recorded != nullptr ? Recorded->ToString() : FString(), LoadedPath);
		if (Name == AddedMeshName)
		{
			UntouchedAddedMeshPath = LoadedPath;
		}
		if (Name == AddedMeshSetPathName)
		{
			AddInfo(FString::Printf(TEXT("Loading: a wrapper of a component created at its level given a path from code holds '%s' (assigned '%s')."), *LoadedPath, UnrecordedAssetPath));
			// The canary of KEB_WrapperPathFromCodeNotKept: the path given from code is not kept, Tan holds the slot's default as with an untouched
			// wrapper, and the record agrees (checked above)
			TestNotEqual(TEXT("Loading: a wrapper of a component created at its level does not keep a path given from code"), LoadedPath, FString(UnrecordedAssetPath));
			TestEqual(TEXT("Loading: a wrapper of a component created at its level given a path from code holds the slot's default, as an untouched one does"), LoadedPath, UntouchedAddedMeshPath);
		}
	}

	// The level root against the metadata of the reloaded map: the components composed for it are the reloaded root's
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	if (TestNotNull(TEXT("World metadata of the reloaded map"), WorldMetaData))
	{
		const verse::entity* LoadedRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
		const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		const UE::EntityMetaData::FEntityMetaDataId RootId = Store.FindEntity(FSoftObjectPath(LoadedRoot));
		const UE::EntityMetaData::Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
		// The entities whose record is flagged not representable read NotRepresentable, every reader Unavailable; the others not
		for (const FName Name : { TransientSlotName, TransientUnderNewName, AddedMeshTransientSlotName, TransientInheritedName })
		{
			const verse::entity* Loaded = FindInLevel(World, Name);
			const UE::EntityMetaData::FEntityMetaDataId Id = Loaded != nullptr ? Store.FindEntity(FSoftObjectPath(Loaded)) : UE::EntityMetaData::FEntityMetaDataId();
			const UE::EntityMetaData::Read::FResolvedEntityId Node = Id.IsSet() && Tree != nullptr ? Tree->FindByStoreEntity(Id) : UE::EntityMetaData::Read::FResolvedEntityId();
			if (!TestTrue(*FString::Printf(TEXT("%s: the reloaded map's tree has its node"), *Name.ToString()), Node.IsSet()))
			{
				continue;
			}
			const bool bFlagged = EnumHasAnyFlags(UE::EntityMetaData::Read::GetResolvedEntityIssues(*Tree, Node), UE::EntityMetaData::EIssue::NotRepresentable);
			TestEqual(*FString::Printf(TEXT("%s: reads NotRepresentable only where a field the level saves holds an object its package does not save"), *Name.ToString()), bFlagged, Name != TransientInheritedName);
		}
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const FEntityMetaDataComposedRecord* RootComposed = RootId.IsSet() && Tree != nullptr ? UE::EntityMetaData::Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(RootId)) : nullptr;
		AddInfo(FString::Printf(TEXT("Level root '%s': class '%s' (%s), record class '%s'."), *LoadedRoot->GetPathName(), *LoadedRoot->GetClass()->GetPathName(), *LoadedRoot->GetClass()->GetName(), RootId.IsSet() && Store.FindMetadata<FEntityMetaDataSavedRecord>(RootId) != nullptr ? *Store.FindMetadata<FEntityMetaDataSavedRecord>(RootId)->ClassPath.ToString() : TEXT("<no record>")));
		if (TestNotNull(TEXT("Level root: the metadata composes a record for it"), RootComposed))
		{
			TArray<TPair<FName, FTopLevelAssetPath>> Composed;
			UE::EntityMetaData::Read::GetComponentClasses(*RootComposed, Composed);
			TArray<FString> ComposedText;
			for (const TPair<FName, FTopLevelAssetPath>& Pair : Composed)
			{
				ComposedText.Add(Pair.Key.ToString() + TEXT("=") + Pair.Value.ToString());
			}
			TArray<FString> LiveText;
			TArray<FString> TransientText;
			for (TNonNullPtr<verse::component> Component : LoadedRoot->GetComponents())
			{
				(Component->HasAnyFlags(RF_Transient) ? TransientText : LiveText).Add(Component->GetName() + TEXT("=") + FTopLevelAssetPath(Component->GetClass()).ToString());
			}
			ComposedText.Sort();
			LiveText.Sort();
			AddInfo(FString::Printf(TEXT("Level root: %d transient component(s) of the reloaded root left out of the comparison (%s)."), TransientText.Num(), *FString::Join(TransientText, TEXT(", "))));
			TestEqual(TEXT("Level root: the composed components are the reloaded root's, its transient ones left out"), FString::Join(ComposedText, TEXT(", ")), FString::Join(LiveText, TEXT(", ")));
		}
		const FEntityMetaDataSavedRecord* RootOwn = RootId.IsSet() ? Store.FindMetadata<FEntityMetaDataSavedRecord>(RootId) : nullptr;
		FEntityMetaDataSavedComponentLevelMap RootMap;
		TMap<FName, EOverriddenPropertyOperation> RootOperations;
		if (TestNotNull(TEXT("Level root: the metadata holds its saved record"), RootOwn) && TestTrue(TEXT("Level root: its saved record's components are readable"), UE::EntityMetaData::Record::DecodeComponentsDelta(*RootOwn, {}, RootMap, RootOperations)))
		{
			for (const TPair<FName, FEntityMetaDataSavedComponentLevel>& Pair : RootMap.Components)
			{
				const FSoftClassPath* ComponentClass = RootOwn->Decoded.ExportClasses.IsSet() ? RootOwn->Decoded.ExportClasses->FindComponentClass(Pair.Key) : nullptr;
				TestFalse(*FString::Printf(TEXT("Level root: the saved record does not list the replication component '%s'"), *Pair.Key.ToString()), ComponentClass != nullptr && ComponentClass->GetAssetPath() == FTopLevelAssetPath(verse::replication_component::StaticClass()));
			}
		}
		for (TNonNullPtr<verse::component> Component : LoadedRoot->GetComponents())
		{
			if (Component->IsA<verse::replication_component>())
			{
				TestTrue(TEXT("Loading: the reloaded level root's replication component is transient, made at runtime"), Component->HasAnyFlags(RF_Transient));
			}
		}
	}

	// Pinned: what package loading produces today, independently of the metadata (a change here is a change in loading behavior)
	if (const verse::entity* Instance = FindInLevel(World, InstanceName))
	{
		const verse::mesh_component* MeshPtr = FindComponent<verse::mesh_component>(*Instance);
		UTEST_NOT_NULL("Loading: the instance has a mesh component", MeshPtr);
		const verse::mesh_component& Mesh = *MeshPtr;
		const UObject* TanPtr = SlotWrapper(Mesh, "Tan");
		UTEST_NOT_NULL("Loading: the instance's mesh has the Tan slot", TanPtr);
		const UObject& Tan = *TanPtr;
		TestFalse(TEXT("Loading: instance keeps its VisibleInternal override"), GetBoolValue(Mesh, "VisibleInternal"));
		TestFalse(TEXT("Loading: instance inherits the prefab's CastShadow"), GetBoolValue(Mesh, "CastShadow"));
		TestEqual(TEXT("Loading: instance gets the prefab's later TranslucencySortPriority"), GetInt64Value(Mesh, "TranslucencySortPriority"), int64(9));
		TestTrue(TEXT("Loading: instance gets the prefab's later CastFarShadow"), GetBoolValue(Mesh, "CastFarShadow"));
		TestTrue(TEXT("Loading: instance gets the prefab's later ReceivesDecals"), GetBoolValue(Mesh, "ReceivesDecals"));
		TestEqual(TEXT("Loading: instance gets the prefab's later Tan scalar"), GetDoubleValue(Tan, "MyScalarParam"), 0.5);
		TestEqual(TEXT("Loading: instance keeps its Tan color R"), GetStructMemberValue(Tan, "MyColorParam", "R"), 0.8);
		TestEqual(TEXT("Loading: instance inherits the prefab's Tan color G"), GetStructMemberValue(Tan, "MyColorParam", "G"), 0.1);
		TestEqual(TEXT("Loading: instance gets the prefab's later Tan color B"), GetStructMemberValue(Tan, "MyColorParam", "B"), 0.6);
		TestEqual(TEXT("Loading: instance keeps its translation"), FindComponent<verse::transform_component>(*Instance)->GetLocalFTransform().GetTranslation(), FVector(300.0, 0.0, 0.0));
	}
	if (const verse::entity* Replaced = FindInLevel(World, ReplacedName))
	{
		const verse::mesh_component* MeshPtr = FindComponent<verse::mesh_component>(*Replaced);
		UTEST_NOT_NULL("Loading: the replaced instance has a mesh component", MeshPtr);
		const verse::mesh_component& Mesh = *MeshPtr;
		const UObject* TanPtr = SlotWrapper(Mesh, "Tan");
		UTEST_NOT_NULL("Loading: the replaced instance's mesh has the Tan slot", TanPtr);
		const UObject& Tan = *TanPtr;
		TestTrue(TEXT("Loading: replaced slot holds the replacing material's class"), Tan.GetClass() == SecondMaterialClass);
		TestEqual(TEXT("Loading: replaced slot keeps its Roughness"), GetDoubleValue(Tan, "Roughness"), 3.5);
		TestFalse(TEXT("Loading: replaced instance keeps its ReceivesDecals override"), GetBoolValue(Mesh, "ReceivesDecals"));
		TestEqual(TEXT("Loading: untouched transform follows the prefab's later translation"), FindComponent<verse::transform_component>(*Replaced)->GetLocalFTransform().GetTranslation(), FVector(0.0, 80.0, 0.0));
	}
	if (const verse::entity* SameClass = FindInLevel(World, SameClassName))
	{
		const UObject& Tan = *SlotWrapper(*FindComponent<verse::mesh_component>(*SameClass), "Tan");
		AddInfo(FString::Printf(TEXT("Loading: a same-class new Tan wrapper has scalar %f, color G %f, B %f (P: 0.5, 0.1, 0.6; class defaults: G %f, B %f)"), GetDoubleValue(Tan, "MyScalarParam"), GetStructMemberValue(Tan, "MyColorParam", "G"), GetStructMemberValue(Tan, "MyColorParam", "B"), GetStructMemberValue(*Tan.GetClass()->GetDefaultObject(), "MyColorParam", "G"), GetStructMemberValue(*Tan.GetClass()->GetDefaultObject(), "MyColorParam", "B")));
		TestEqual(TEXT("Loading: the same-class new Tan wrapper keeps its scalar"), GetDoubleValue(Tan, "MyScalarParam"), 0.75);
	}
	if (const verse::entity* SetPath = FindInLevel(World, SetPathName))
	{
		const UVerseAssetPtr* Tan = Cast<UVerseAssetPtr>(SlotWrapper(*FindComponent<verse::mesh_component>(*SetPath), "Tan"));
		TestEqual(TEXT("Loading: a path assigned from code without an override is not saved: the prefab's path"), Tan != nullptr ? UE::EntityMetaData::Tests::Utils::GetWrapperAssetPath(*Tan).ToString() : FString(), PrefabTanPath);
	}
	if (const verse::entity* TransientSlot = FindInLevel(World, TransientSlotName))
	{
		const UObject* Tan = SlotWrapper(*FindComponent<verse::mesh_component>(*TransientSlot), "Tan");
		AddInfo(FString::Printf(TEXT("Loading: a slot set to a transient wrapper holds '%s' of class %s, archetype '%s'."), *GetPathNameSafe(Tan), *GetNameSafe(Tan != nullptr ? Tan->GetClass() : nullptr), *GetPathNameSafe(Tan != nullptr ? Tan->GetArchetype() : nullptr)));
		// KEB_NullNonNullableFieldTakesArchetypeObject: the slot saved as null takes the object the prefab's mesh holds there, of its class
		const UObject* PrefabTan = SlotWrapper(*FindComponent<verse::mesh_component>(*PrefabRoot()), "Tan");
		TestTrue(TEXT("Known engine behavior KEB_NullNonNullableFieldTakesArchetypeObject changed: a slot set to a transient wrapper loads a copy of the prefab's wrapper, of its class (KEB_NullNonNullableFieldTakesArchetypeObject)"), Tan != nullptr && PrefabTan != nullptr && Tan->GetClass() == PrefabTan->GetClass() && GetPathNameSafe(Tan->GetArchetype()) == GetPathNameSafe(PrefabTan));
	}
	if (const verse::entity* TransientInherited = FindInLevel(World, TransientInheritedName))
	{
		const UObject* Tan = SlotWrapper(*FindComponent<verse::mesh_component>(*TransientInherited), "Tan");
		TestTrue(TEXT("Loading: an instanced wrapper saved by nothing is instanced from the prefab's again"), Tan != nullptr && !Tan->HasAnyFlags(RF_Transient));
		if (Tan != nullptr)
		{
			TestEqual(TEXT("Loading: the transient wrapper's color is not saved: the prefab's"), GetStructMemberValue(*Tan, "MyColorParam", "R"), GetStructMemberValue(*SlotWrapper(*FindComponent<verse::mesh_component>(*PrefabRoot()), "Tan"), "MyColorParam", "R"));
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
