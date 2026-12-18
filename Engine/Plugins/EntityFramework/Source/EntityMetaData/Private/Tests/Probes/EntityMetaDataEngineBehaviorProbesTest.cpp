// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "Assets/VerseMaterialReflection.h"
#include "Colors/VerseColor.h"
#include "Editor.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityClassMetaData.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "Tests/EntityMetaDataKnownEngineBehaviorsTestTypes.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "EntityWorldMetaData.h"
#include "FileHelpers.h"
#include "Interfaces/IPluginManager.h"
#include "LevelEntity.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "MeshEntityComponent.h"
#include "MetaData/MeshMaterialSlots.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "Misc/OutputDevice.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeLock.h"
#include "ScopedTransaction.h"
#include "StructUtils/PropertyBag.h"
#include "Serialization/ObjectReader.h"
#include "Serialization/ObjectWriter.h"
#include "Serialization/StructuredArchiveAdapters.h"
#include "UObject/CoreRedirects.h"
#include "UObject/UObjectIterator.h"
#include "VerseVM/VVMNames.h"
#include "HAL/IConsoleManager.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Record/EntityMetaDataRecordPath.h"
#include "Misc/StringBuilder.h"
#include "Tests/Probes/EntityMetaDataRecordPathProbeTypes.h"
#include "UObject/OverriddenPropertySet.h"
#include "UObject/UnrealType.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "HAL/FileManager.h"
#include "MetaData/MeshComponentMetaData.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SolBuildResults.h"
#include "SolarisLoadCompilerModule.h"
#include "TransformEntityComponent.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "Algo/Find.h"
#include "Materials/Material.h"

/*
 * The canaries of the known engine behaviors the entity metadata mirrors: each asserts the engine behavior itself, and fails with "Known
 * engine behavior KEB_<RuleName> changed" the day the engine behaves differently. The catalog of the behaviors, with the code each one
 * concerns, is EntityMetaDataKnownEngineBehaviors.h (Entity module, MetaData/LoadingRules).
 */

namespace UE::EntityMetaData::Tests::KnownEngineBehaviors
{

static FString Changed(const TCHAR* InId)
{
	return FString::Printf(TEXT("Known engine behavior %s changed: see EntityMetaDataKnownEngineBehaviors.h"), InId);
}

/**
 * Generates the map a canary loads in InFolder (the test's content folder) and loads it; nothing loaded here is saved. The map is the truck map
 * (PrepareTruckMap) when the plugins it uses are enabled, otherwise, unless bInTruckMapOnly, the gym (PrepareGym). The content-driven canaries
 * (KEB_VerseColorReachesMIDOpaque, KEB_NonIdentifierSlotsGetNoField) take the truck map only: its content shows both behaviors (the test
 * material's MyColorParam has alpha 0, the truck mesh has slots whose names are not Verse identifiers) and the gym has neither; on the
 * truck map, a content-driven canary that observes nothing fails, since the content no longer shows what the canary pins. Returns null
 * when no map could be made: an info when the plugins are not enabled (nothing to check), errors when generating failed.
 */
static UWorld* LoadTestMap(FAutomationTestBase& InTest, const FString& InFolder, FString& OutMapPackage, bool bInTruckMapOnly = false)
{
	using namespace UE::EntityMetaData::Tests::Content;
	OutMapPackage.Reset();
	const bool bTruckPlugins = UE::EntityMetaData::Tests::Utils::HasTestContent() && IPluginManager::Get().FindEnabledPlugin(TEXT("VerseEngineAssets")).IsValid();
	FString MapFilename;
	if (bTruckPlugins || bInTruckMapOnly)
	{
		FTruckMapContent Truck;
		if (!PrepareTruckMap(InTest, InFolder, Truck))
		{
			return nullptr;
		}
		OutMapPackage = Truck.MapPackage;
		MapFilename = Truck.MapFilename;
	}
	else
	{
		if (!PrepareGym(InTest, InFolder, MapFilename))
		{
			return nullptr;
		}
		OutMapPackage = GymPackage(InFolder, GymMapName);
	}
	FEditorFileUtils::LoadMap(MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
	return GEditor->GetEditorWorldContext().World();
}

/**
 * A mesh component of the map that was instanced from a prefab's template component, on a prefab instance's root or on
 * one of its child entities: its archetype is a template object rather than its class default object.
 */
static verse::mesh_component* FindTemplateInstancedMesh(UWorld& InWorld)
{
	using namespace UE::EntityMetaData::Tests::Utils;

	for (TObjectIterator<verse::entity> It; It; ++It)
	{
		// Entities of the map, in its package or in their own (one file per entity)
		if (It->GetTypedOuter<UWorld>() != &InWorld || It->IsTemplate())
		{
			continue;
		}
		verse::mesh_component* Mesh = FindMeshComponent(**It);
		const UObject* Archetype = Mesh != nullptr ? Mesh->GetArchetype() : nullptr;
		if (Archetype != nullptr && !Archetype->HasAnyFlags(RF_ClassDefaultObject))
		{
			return Mesh;
		}
	}
	return nullptr;
}

/** Whether a name is an identifier Verse accepts as a field name: a letter or underscore, then letters, digits or underscores. */
static bool IsVerseIdentifier(const FString& InName)
{
	if (InName.IsEmpty() || !(FChar::IsAlpha(InName[0]) || InName[0] == TEXT('_')))
	{
		return false;
	}
	for (const TCHAR Char : InName)
	{
		if (!(FChar::IsAlnum(Char) || Char == TEXT('_')))
		{
			return false;
		}
	}
	return true;
}

/** The first property of a material wrapper holding a Verse color (no alpha), or null. */
static const FStructProperty* FindColorParameter(const verse::material& InMaterial)
{
	for (TFieldIterator<FStructProperty> It(InMaterial.GetClass()); It; ++It)
	{
		if (It->Struct != nullptr && It->Struct->GetFName() == StaticStruct<verse::color>()->GetFName())
		{
			return *It;
		}
	}
	return nullptr;
}

/** Records what is logged while the device exists, from any thread, so a canary can assert which conversions log and how. */
class FCapturedLog : public FOutputDevice
{
public:
	struct FLine
	{
		FName Category;
		ELogVerbosity::Type Verbosity = ELogVerbosity::NoLogging;
		FString Message;
	};

	FCapturedLog()
	{
		GLog->AddOutputDevice(this);
	}

	virtual ~FCapturedLog() override
	{
		GLog->RemoveOutputDevice(this);
	}

	virtual void Serialize(const TCHAR* InMessage, ELogVerbosity::Type InVerbosity, const FName& InCategory) override
	{
		FScopeLock Lock(&Mutex);
		Lines.Add({ InCategory, ELogVerbosity::Type(InVerbosity & ELogVerbosity::VerbosityMask), InMessage });
	}

	virtual bool CanBeUsedOnMultipleThreads() const override
	{
		return true;
	}

	/** The lines whose message names InWord, once everything logged so far has reached this device. */
	TArray<FLine> FindLines(const FString& InWord)
	{
		GLog->Flush();
		FScopeLock Lock(&Mutex);
		return Lines.FilterByPredicate([&InWord](const FLine& Line) { return Line.Message.Contains(InWord); });
	}

	/** One line per entry: "Category Verbosity: message", or "no log". */
	static FString Describe(const TArray<FLine>& InLines)
	{
		if (InLines.IsEmpty())
		{
			return TEXT("no log");
		}
		TArray<FString> Parts;
		for (const FLine& Line : InLines)
		{
			Parts.Add(FString::Printf(TEXT("%s %s: %s"), *Line.Category.ToString(), ToString(Line.Verbosity), *Line.Message));
		}
		return FString::Join(Parts, TEXT(" | "));
	}

private:
	FCriticalSection Mutex;
	TArray<FLine> Lines;
};

/** Whether InLines holds exactly one line, of this category and verbosity. */
static bool IsSingleLine(const TArray<FCapturedLog::FLine>& InLines, FName InCategory, ELogVerbosity::Type InVerbosity)
{
	return InLines.Num() == 1 && InLines[0].Category == InCategory && InLines[0].Verbosity == InVerbosity;
}

/**
 * Converts one saved value into the property of the same name of another struct, the way a reader could reuse loading
 * without loading any object: the value is held in a one-property property bag (as a record holds it), written as tagged
 * properties, and read back through InTargetStruct's SerializeTaggedProperties, which runs the same tag lookup and
 * ConvertFromType dispatch as loading (UStruct::SerializeVersionedTaggedProperties). Only exported functions are used:
 * FPropertyTag's own read and write functions are internal to CoreUObject, so a helper outside it cannot go through them
 * directly (UE::Private::WriteToBuffer / ReadFromBuffer in InstanceDataTransforms.cpp can). Probe only, to compare with
 * loading.
 */
static void ConvertThroughPropertyBag(const FProperty& InSourceProperty, const void* InSourceContainer, const UScriptStruct& InTargetStruct, void* InOutTargetContainer)
{
	FInstancedPropertyBag Source;
	Source.AddProperties({ FPropertyBagPropertyDesc(InSourceProperty.GetFName(), &InSourceProperty) });
	Source.SetValue(InSourceProperty.GetFName(), &InSourceProperty, InSourceContainer);
	const UPropertyBag* SourceStruct = Source.GetPropertyBagStruct();

	TArray<uint8> Buffer;
	{
		FObjectWriter Writer(Buffer);
		FStructuredArchiveFromArchive StructuredWriter(Writer);
		SourceStruct->SerializeTaggedProperties(StructuredWriter.GetSlot(), Source.GetMutableValue().GetMemory(), SourceStruct, nullptr);
	}

	FObjectReader Reader(Buffer);
	FStructuredArchiveFromArchive StructuredReader(Reader);
	InTargetStruct.SerializeTaggedProperties(StructuredReader.GetSlot(), static_cast<uint8*>(InOutTargetContainer), &InTargetStruct, nullptr);
}

} // namespace UE::EntityMetaData::Tests::KnownEngineBehaviors

/**
 * KEB_LevelRootTransientReplicationComponent (removed): a loaded map's level root holds a transient replication component, which the
 * metadata leaves out as every transient object: the components composed for the level root are its loaded components except its
 * transient ones.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKEBLevelRootTransientReplicationComponentTest, UE_ENTITY_METADATA_MANUAL_TESTS ".KnownEngineBehavior.LevelRootTransientReplicationComponent", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FKEBLevelRootTransientReplicationComponentTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::KnownEngineBehaviors;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("KEB_LevelRootTransientReplicationComponent"));
	FString MapPackage;
	UWorld* World = LoadTestMap(*this, TestContent.GetPackagePath(), MapPackage);
	if (World == nullptr)
	{
		return true;
	}
	const verse::entity* Root = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	TArray<FString> Live;
	TArray<FString> Transient;
	for (TNonNullPtr<verse::component> Component : Root->GetComponents())
	{
		(Component->HasAnyFlags(RF_Transient) ? Transient : Live).Add(Component->GetName() + TEXT("=") + FTopLevelAssetPath(Component->GetClass()).ToString());
	}
	AddInfo(FString::Printf(TEXT("'%s': the level root's transient components: %s."), *MapPackage, *FString::Join(Transient, TEXT(", "))));
	// What makes the composed-against-loaded comparison leave a component out: the runtime's replication component, while
	// Entity.Net.MakeLevelEntityAlwaysRelevant is on
	TestTrue(FString::Printf(TEXT("'%s': its level root holds a transient component once loaded, for the metadata to leave out"), *MapPackage), !Transient.IsEmpty());

	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	// A copy: the composed record the tree gives is valid only while the metadata is in use
	TOptional<FEntityMetaDataComposedRecord> ComposedRecord;
	if (TestNotNull(TEXT("The map has entity metadata"), WorldMetaData))
	{
		const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		const UE::EntityMetaData::FEntityMetaDataId RootId = Store.FindEntity(FSoftObjectPath(Root));
		// Read through the level root's node of the world's resolved entity tree
		const UE::EntityMetaData::Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
		const UE::EntityMetaData::Read::FResolvedEntityId RootNode = Tree != nullptr ? Tree->FindByStoreEntity(RootId) : UE::EntityMetaData::Read::FResolvedEntityId();
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		if (const FEntityMetaDataComposedRecord* Found = (Tree != nullptr && RootNode.IsSet()) ? UE::EntityMetaData::Read::FindComposedRecord(*Tree, RootNode) : nullptr)
		{
			ComposedRecord = *Found;
		}
	}
	if (TestNotNull(TEXT("The metadata composes a record for the level root"), ComposedRecord.GetPtrOrNull()))
	{
		TArray<TPair<FName, FTopLevelAssetPath>> Classes;
		UE::EntityMetaData::Read::GetComponentClasses(*ComposedRecord, Classes);
		TArray<FString> Composed;
		for (const TPair<FName, FTopLevelAssetPath>& Pair : Classes)
		{
			Composed.Add(Pair.Key.ToString() + TEXT("=") + Pair.Value.ToString());
		}
		Composed.Sort();
		Live.Sort();
		TestEqual(TEXT("The level root's composed components are its loaded ones, the transient ones left out"), FString::Join(Composed, TEXT(", ")), FString::Join(Live, TEXT(", ")));
	}

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/** KEB_ArchetypeByClassAndName: the archetype of an object on load is the object of the same class and name under its outer's archetype. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKEBArchetypeByClassAndNameTest, UE_ENTITY_METADATA_MANUAL_TESTS ".KnownEngineBehavior.ArchetypeByClassAndName", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FKEBArchetypeByClassAndNameTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::KnownEngineBehaviors;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("KEB_ArchetypeByClassAndName"));
	FString MapPackage;
	UWorld* World = LoadTestMap(*this, TestContent.GetPackagePath(), MapPackage);
	if (World == nullptr)
	{
		return true;
	}

	verse::mesh_component* Mesh = FindTemplateInstancedMesh(*World);
	UTEST_NOT_NULL(FString::Printf(TEXT("'%s' places a mesh instanced from a prefab's template component"), *MapPackage), Mesh);
	const UObject* Template = Mesh->GetArchetype();
	UObject* Instance = Mesh->GetOuter();

	const UObject* SameName = UObject::GetArchetypeFromRequiredInfo(Mesh->GetClass(), Instance, Mesh->GetFName(), Mesh->GetFlags());
	TestTrue(FString::Printf(TEXT("%s (a component named '%s' under '%s' gets '%s' as archetype, got '%s')"), *Changed(TEXT("KEB_ArchetypeByClassAndName")), *Mesh->GetName(), *Instance->GetName(), *GetPathNameSafe(Template), *GetPathNameSafe(SameName)), SameName == Template);

	const UObject* OtherName = UObject::GetArchetypeFromRequiredInfo(Mesh->GetClass(), Instance, FName(TEXT("NoTemplateHasThisName")), Mesh->GetFlags());
	TestTrue(FString::Printf(TEXT("%s (a component whose name no template component has gets its class default object, got '%s')"), *Changed(TEXT("KEB_ArchetypeByClassAndName")), *GetPathNameSafe(OtherName)), OtherName == Mesh->GetClass()->GetDefaultObject());

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * KEB_ComponentNamesAreClassAndIndex: a new component is named class + index, and a re-added one gets its old name; a new entity gets a unique name.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKEBComponentNamesAreClassAndIndexTest, UE_ENTITY_METADATA_MANUAL_TESTS ".KnownEngineBehavior.ComponentNamesAreClassAndIndex", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FKEBComponentNamesAreClassAndIndexTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::KnownEngineBehaviors;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("KEB_ComponentNamesAreClassAndIndex"));
	FString MapPackage;
	UWorld* World = LoadTestMap(*this, TestContent.GetPackagePath(), MapPackage);
	if (World == nullptr)
	{
		return true;
	}

	verse::mesh_component* Mesh = FindTemplateInstancedMesh(*World);
	UTEST_NOT_NULL(FString::Printf(TEXT("'%s' places a mesh instanced from a prefab's template component"), *MapPackage), Mesh);
	verse::entity* Instance = Cast<verse::entity>(Mesh->GetOuter());
	UTEST_NOT_NULL("The mesh component's outer is its entity", Instance);

	// Edited in memory only: the map is dropped without saving at the end.
	const FName OldName = Mesh->GetFName();
	UClass* MeshClass = Mesh->GetClass();
	verse::component* NewComponent = nullptr;
	verse::entity* NewEntity = nullptr;
	{
		const FScopedTransaction Transaction(NSLOCTEXT("KnownEngineBehaviorsTest", "ReplaceComponent", "Replace component"));
		UTEST_TRUE("The mesh component was deleted", UE::SceneGraphAPI::DestroyComponent(Instance, Mesh));
		NewComponent = UE::SceneGraphAPI::CreateComponent(Instance, MeshClass);
		NewEntity = UE::SceneGraphAPI::CreateEntity(Instance, verse::entity::StaticClass(), FName(TEXT("UniqueSuffixProbe")));
	}
	UTEST_NOT_NULL("A mesh component of the same class was added", NewComponent);

	TestTrue(FString::Printf(TEXT("%s (the re-added component is named '%s', the deleted one was '%s')"), *Changed(TEXT("KEB_ComponentNamesAreClassAndIndex")), *NewComponent->GetName(), *OldName.ToString()), NewComponent->GetFName() == OldName);
	TestTrue(FString::Printf(TEXT("%s (a new component's name '%s' is its class name '%s' and an index)"), *Changed(TEXT("KEB_ComponentNamesAreClassAndIndex")), *NewComponent->GetName(), *MeshClass->GetName()), NewComponent->GetFName().GetPlainNameString() == MeshClass->GetName());
	TestTrue(FString::Printf(TEXT("%s (a new entity's name '%s' carries a unique suffix after its prefix 'UniqueSuffixProbe')"), *Changed(TEXT("KEB_ComponentNamesAreClassAndIndex")), NewEntity != nullptr ? *NewEntity->GetName() : TEXT("<none>")), NewEntity != nullptr && NewEntity->GetFName().GetPlainNameString() != TEXT("UniqueSuffixProbe"));

	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * KEB_VerseColorReachesMIDOpaque: a Verse color parameter reaches the slot's MID with alpha 1 whatever the material's own alpha, or with the
 * material's alpha when the color's content keeps it (verse::MaterialReflection::ShouldPreserveColorAlpha and Verse.Material.PreserveColorAlpha).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKEBVerseColorReachesMIDOpaqueTest, UE_ENTITY_METADATA_MANUAL_TESTS ".KnownEngineBehavior.VerseColorReachesMIDOpaque", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FKEBVerseColorReachesMIDOpaqueTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::KnownEngineBehaviors;
	using namespace UE::EntityMetaData::Tests::Utils;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("KEB_VerseColorReachesMIDOpaque"));
	FString MapPackage;
	UWorld* World = LoadTestMap(*this, TestContent.GetPackagePath(), MapPackage, /*bTruckMapOnly*/ true);
	if (World == nullptr)
	{
		return true;
	}

	// InitializeMID does nothing when nothing can render unless these say otherwise, which is the case under -nullrhi.
	const FScopedBoolCVar InitMID(UE::EntityMetaData::Tests::Utils::SettingNames::InitMIDOnServer, true);
	const FScopedBoolCVar SetParameters(UE::EntityMetaData::Tests::Utils::SettingNames::SetInternalMaterialParamsOnServer, true);
	UTEST_TRUE("The Verse material cvars exist", InitMID.Variable != nullptr && SetParameters.Variable != nullptr);

	int32 NumObserved = 0;
	for (TObjectIterator<verse::mesh_component> It; It && NumObserved == 0; ++It)
	{
		// Components of the map's entities, in its package or in their own (one file per entity)
		if (It->GetTypedOuter<UWorld>() != World || It->IsTemplate())
		{
			continue;
		}
		for (TFieldIterator<FObjectProperty> PropertyIt(It->GetClass()); PropertyIt && NumObserved == 0; ++PropertyIt)
		{
			if (!UE::SceneGraph::MeshMaterialSlots::IsSlotField(**PropertyIt))
			{
				continue;
			}
			verse::material* Wrapper = Cast<verse::material>(PropertyIt->GetObjectPropertyValue_InContainer(*It));
			const FStructProperty* Color = Wrapper != nullptr ? FindColorParameter(*Wrapper) : nullptr;
			UMaterialInterface* Material = Wrapper != nullptr ? Wrapper->Get<UMaterialInterface>() : nullptr;
			if (Wrapper == nullptr || Color == nullptr || Material == nullptr)
			{
				continue;
			}

			const FName PublicName = verse::MaterialReflection::GetAccessorStoragePublicName(Color);
			const FName ParameterName = PublicName.IsNone() ? ::Verse::Names::UEPropToVerseFName(Color->GetFName()) : PublicName;
			FLinearColor MaterialValue;
			if (!Material->GetVectorParameterValue(FHashedMaterialParameterInfo(ParameterName), MaterialValue) || FMath::IsNearlyEqual(MaterialValue.A, 1.f))
			{
				AddInfo(FString::Printf(TEXT("'%s' parameter '%s': the material's own alpha is 1 or unreadable, so forcing it cannot be told apart."), *Material->GetName(), *ParameterName.ToString()));
				continue;
			}

			// A new wrapper copied from the slot's, so the placed one is left as it is; constructing it makes its MID.
			verse::material* Copy = NewObject<verse::material>(GetTransientPackage(), Wrapper->GetClass(), NAME_None, RF_Transient, Wrapper);
			UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Copy->GetMaterialInterface());
			if (!TestNotNull(FString::Printf(TEXT("'%s' wrapper builds a MID"), *Wrapper->GetClass()->GetName()), MID))
			{
				return true;
			}
			FLinearColor MIDValue;
			UTEST_TRUE(FString::Printf(TEXT("The MID has vector parameter '%s'"), *ParameterName.ToString()), MID->GetVectorParameterValue(FHashedMaterialParameterInfo(ParameterName), MIDValue));
			const verse::color& VerseValue = *Color->ContainerPtrToValuePtr<verse::color>(Copy);
			AddInfo(FString::Printf(TEXT("'%s' parameter '%s': material %s, Verse (%f, %f, %f), MID %s."), *Material->GetName(), *ParameterName.ToString(), *MaterialValue.ToString(), VerseValue.R, VerseValue.G, VerseValue.B, *MIDValue.ToString()));
			const IConsoleVariable* PreserveAlpha = IConsoleManager::Get().FindConsoleVariable(UE::EntityMetaData::Tests::Utils::SettingNames::PreserveColorAlpha);
			const bool bKeepsMaterialAlpha = PreserveAlpha != nullptr && PreserveAlpha->GetBool() && verse::MaterialReflection::ShouldPreserveColorAlpha(Color);
			const float ExpectedAlpha = bKeepsMaterialAlpha ? MaterialValue.A : 1.f;
			TestTrue(FString::Printf(TEXT("%s (the MID's alpha for '%s' is %f, the material's own is %f, expected %f: the content %s the material's alpha)"), *Changed(TEXT("KEB_VerseColorReachesMIDOpaque")), *ParameterName.ToString(), MIDValue.A, MaterialValue.A, ExpectedAlpha, bKeepsMaterialAlpha ? TEXT("keeps") : TEXT("does not keep")), FMath::IsNearlyEqual(MIDValue.A, ExpectedAlpha));
			++NumObserved;
		}
	}

	if (NumObserved == 0)
	{
		AddError(FString::Printf(TEXT("No slot material in '%s' has a Verse color parameter whose own alpha is not 1, so KEB_VerseColorReachesMIDOpaque is no longer observed: give the content such a material again, or move the canary to content that has one."), *MapPackage));
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/** KEB_NonIdentifierSlotsGetNoField: a mesh slot whose name is not a Verse identifier gets no field on the generated class. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKEBNonIdentifierSlotsGetNoFieldTest, UE_ENTITY_METADATA_MANUAL_TESTS ".KnownEngineBehavior.NonIdentifierSlotsGetNoField", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FKEBNonIdentifierSlotsGetNoFieldTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::KnownEngineBehaviors;

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("KEB_NonIdentifierSlotsGetNoField"));
	FString MapPackage;
	UWorld* World = LoadTestMap(*this, TestContent.GetPackagePath(), MapPackage, /*bTruckMapOnly*/ true);
	if (World == nullptr)
	{
		return true;
	}

	TSet<const UClass*> Checked;
	int32 NumNonIdentifierSlots = 0;
	for (TObjectIterator<verse::mesh_component> It; It; ++It)
	{
		// Components of the map's entities, in its package or in their own (one file per entity)
		if (It->GetTypedOuter<UWorld>() != World || It->IsTemplate() || Checked.Contains(It->GetClass()))
		{
			continue;
		}
		Checked.Add(It->GetClass());
		const UStaticMesh* Asset = Cast<UStaticMesh>(It->GetUEAsset());
		if (Asset == nullptr)
		{
			continue;
		}

		// The Verse names of the class's slot fields, and the same with only identifier characters kept, so a field
		// generated later under a sanitized version of the slot name is recognized too.
		TSet<FString> FieldNames;
		for (TFieldIterator<FProperty> PropertyIt(It->GetClass()); PropertyIt; ++PropertyIt)
		{
			if (UE::SceneGraph::MeshMaterialSlots::IsSlotField(**PropertyIt))
			{
				FieldNames.Add(::Verse::Names::UEPropToVerseFName(PropertyIt->GetFName()).ToString());
			}
		}

		for (const FStaticMaterial& Slot : Asset->GetStaticMaterials())
		{
			const FString SlotName = Slot.MaterialSlotName.ToString();
			if (Slot.MaterialSlotName.IsNone() || IsVerseIdentifier(SlotName))
			{
				continue;
			}
			++NumNonIdentifierSlots;
			FString Sanitized;
			for (const TCHAR Char : SlotName)
			{
				if (FChar::IsAlnum(Char) || Char == TEXT('_'))
				{
					Sanitized.AppendChar(Char);
				}
			}
			AddInfo(FString::Printf(TEXT("'%s' slot '%s' is not a Verse identifier."), *Asset->GetName(), *SlotName));
			TestTrue(FString::Printf(TEXT("%s ('%s' has a field for slot '%s')"), *Changed(TEXT("KEB_NonIdentifierSlotsGetNoField")), *It->GetClass()->GetName(), *SlotName), !FieldNames.Contains(SlotName) && (Sanitized.IsEmpty() || !FieldNames.Contains(Sanitized)));
		}
	}

	if (NumNonIdentifierSlots == 0)
	{
		AddError(FString::Printf(TEXT("No mesh in '%s' has a slot name that is not a Verse identifier, so KEB_NonIdentifierSlotsGetNoField is no longer observed: give the content such a slot again, or move the canary to content that has one."), *MapPackage));
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	return true;
}

/**
 * Base of the KEB_RenamedOrRetypedPropertyConvertedOnLoad canaries: the conversions under test log warnings by design, which the canaries assert
 * themselves rather than letting them fail the test.
 */
class FKEBRenamedOrRetypedPropertyTestBase : public FAutomationTestBase
{
public:
	FKEBRenamedOrRetypedPropertyTestBase(const FString& InName, const bool bInComplexTask)
		: FAutomationTestBase(InName, bInComplexTask)
	{
	}

	virtual bool SuppressLogWarnings() override
	{
		return true;
	}
};

/**
 * KEB_RenamedOrRetypedPropertyConvertedOnLoad: a saved property renamed or retyped since the save is dropped or converted per value; loading goes on.
 *
 * Saves FEntityMetaDataKEBRetypedPropertySaved and loads the bytes as FEntityMetaDataKEBRetypedPropertyCurrent through
 * UStruct::SerializeTaggedProperties, the function UObject::SerializeScriptProperties calls for every object loaded from a
 * package (a component's properties included) and UScriptStruct::SerializeItem calls for a struct property's members:
 * the same tag lookup, ConvertFromType dispatch and skip logic (UStruct::SerializeVersionedTaggedProperties). What differs
 * from a package load is only the archive (a memory archive at the current file version rather than a linker), which
 * none of the conversions this test checks depend on.
 */
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FKEBRenamedOrRetypedPropertyConvertedOnLoadTest, FKEBRenamedOrRetypedPropertyTestBase, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".KnownEngineBehavior.RenamedOrRetypedPropertyConvertedOnLoad", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FKEBRenamedOrRetypedPropertyConvertedOnLoadTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::KnownEngineBehaviors;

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

	UScriptStruct* SavedStruct = FEntityMetaDataKEBRetypedPropertySaved::StaticStruct();
	UScriptStruct* CurrentStruct = FEntityMetaDataKEBRetypedPropertyCurrent::StaticStruct();

	TArray<uint8> Bytes;
	{
		FObjectWriter Writer(Bytes);
		FStructuredArchiveFromArchive StructuredWriter(Writer);
		SavedStruct->SerializeTaggedProperties(StructuredWriter.GetSlot(), reinterpret_cast<uint8*>(&Saved), SavedStruct, nullptr);
	}

	FEntityMetaDataKEBRetypedPropertyCurrent Loaded;
	FCapturedLog Log;
	{
		FObjectReader Reader(Bytes);
		FStructuredArchiveFromArchive StructuredReader(Reader);
		CurrentStruct->SerializeTaggedProperties(StructuredReader.GetSlot(), reinterpret_cast<uint8*>(&Loaded), CurrentStruct, nullptr);
	}

	const FName ClassCategory(TEXT("LogClass"));
	const FName EnumCategory(TEXT("LogEnum"));
	const FEntityMetaDataKEBRetypedPropertyCurrent Defaults;

	// Every observed value and log, so a changed canary says what the engine does now.
	auto Report = [this, &Log](const TCHAR* Field, const FString& Value, const TCHAR* LogWord = nullptr)
	{
		AddInfo(FString::Printf(TEXT("%s: loaded %s; %s"), Field, *Value, *FCapturedLog::Describe(Log.FindLines(LogWord != nullptr ? LogWord : Field))));
	};
	Report(TEXT("Unchanged"), LexToString(Loaded.Unchanged));
	Report(TEXT("RenamedOld"), FString::Printf(TEXT("RenamedNew = %d"), Loaded.RenamedNew));
	Report(TEXT("Widened"), LexToString(Loaded.Widened));
	Report(TEXT("Narrowed"), LexToString(int32(Loaded.Narrowed)));
	Report(TEXT("BoolToInt"), LexToString(Loaded.BoolToInt));
	Report(TEXT("IntToBool"), LexToString(Loaded.IntToBool));
	Report(TEXT("ByteToInt"), LexToString(Loaded.ByteToInt));
	Report(TEXT("FloatToInt"), LexToString(Loaded.FloatToInt));
	Report(TEXT("NameToString"), Loaded.NameToString);
	Report(TEXT("ColorToLinearColor"), Loaded.ColorToLinearColor.ToString());
	Report(TEXT("EnumValueKept"), LexToString(uint8(Loaded.EnumValueKept)));
	Report(TEXT("EnumValueRemoved"), LexToString(uint8(Loaded.EnumValueRemoved)), TEXT("Removed"));

	TestEqual(TEXT("The unchanged property loads as saved"), Loaded.Unchanged, 5);

	TestTrue(FString::Printf(TEXT("%s (a property renamed with no redirect is dropped silently: RenamedNew keeps its default)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), Loaded.RenamedNew == Defaults.RenamedNew && Log.FindLines(TEXT("RenamedOld")).IsEmpty());

	TestTrue(FString::Printf(TEXT("%s (int8 -5 into int64 loads -5, silently)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), Loaded.Widened == -5 && Log.FindLines(TEXT("Widened")).IsEmpty());

	TestTrue(FString::Printf(TEXT("%s (int64 300 into int8 wraps to 44 with a LogClass Warning)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), Loaded.Narrowed == 44 && IsSingleLine(Log.FindLines(TEXT("Narrowed")), ClassCategory, ELogVerbosity::Warning));

	TestTrue(FString::Printf(TEXT("%s (bool true into int32 loads 1, silently)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), Loaded.BoolToInt == 1 && Log.FindLines(TEXT("BoolToInt")).IsEmpty());

	TestTrue(FString::Printf(TEXT("%s (int32 2 into bool loads true with a LogClass Log line)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), Loaded.IntToBool && IsSingleLine(Log.FindLines(TEXT("IntToBool")), ClassCategory, ELogVerbosity::Log));

	TestTrue(FString::Printf(TEXT("%s (a byte 200 with no enum into int32 loads -56, silently: read as int8)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), Loaded.ByteToInt == -56 && Log.FindLines(TEXT("ByteToInt")).IsEmpty());

	TestTrue(FString::Printf(TEXT("%s (float -2.75 into int32 truncates to -2 with a LogClass Warning)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), Loaded.FloatToInt == -2 && IsSingleLine(Log.FindLines(TEXT("FloatToInt")), ClassCategory, ELogVerbosity::Warning));

	TestTrue(FString::Printf(TEXT("%s (a name into a string is dropped silently: the string keeps its default)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), Loaded.NameToString == Defaults.NameToString && Log.FindLines(TEXT("NameToString")).IsEmpty());

	TestTrue(FString::Printf(TEXT("%s (an FColor into an FLinearColor is dropped with a LogClass Warning: the color keeps its default)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), Loaded.ColorToLinearColor == Defaults.ColorToLinearColor && IsSingleLine(Log.FindLines(TEXT("ColorToLinearColor")), ClassCategory, ELogVerbosity::Warning));

	TestTrue(FString::Printf(TEXT("%s (an enum value whose name still exists loads as saved, silently)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), Loaded.EnumValueKept == EEntityMetaDataKEBRetypedPropertyCurrentEnum::Kept && Loaded.EnumValueKept != Defaults.EnumValueKept && Log.FindLines(TEXT("EnumValueKept")).IsEmpty()); //-V590

	const int64 EnumMax = StaticEnum<EEntityMetaDataKEBRetypedPropertyCurrentEnum>()->GetMaxEnumValue();
	TestTrue(FString::Printf(TEXT("%s (an enum value whose name is gone loads as the enum's _MAX with a LogEnum Warning)"), *Changed(TEXT("KEB_RenamedOrRetypedPropertyConvertedOnLoad"))), int64(Loaded.EnumValueRemoved) == EnumMax && IsSingleLine(Log.FindLines(TEXT("Removed")), EnumCategory, ELogVerbosity::Warning));

	// A reader could convert values through the engine instead of loading whole objects: compare that with loading.
	int32 NumMatching = 0;
	int32 NumCompared = 0;
	for (TFieldIterator<FProperty> It(CurrentStruct); It; ++It)
	{
		FProperty* SourceProperty = SavedStruct->FindPropertyByName(It->GetFName());
		if (SourceProperty == nullptr)
		{
			continue;
		}
		FEntityMetaDataKEBRetypedPropertyCurrent Converted;
		ConvertThroughPropertyBag(*SourceProperty, &Saved, *CurrentStruct, &Converted);
		const bool bSame = It->Identical_InContainer(&Converted, &Loaded);
		NumMatching += bSame ? 1 : 0;
		++NumCompared;
		if (!bSame)
		{
			FString ConvertedText;
			FString LoadedText;
			It->ExportTextItem_InContainer(ConvertedText, &Converted, nullptr, nullptr, PPF_None);
			It->ExportTextItem_InContainer(LoadedText, &Loaded, nullptr, nullptr, PPF_None);
			AddInfo(FString::Printf(TEXT("Converting '%s' through a property bag gives %s, loading gives %s."), *It->GetName(), *ConvertedText, *LoadedText));
		}
	}
	AddInfo(FString::Printf(TEXT("Converting through a property bag matches loading for %d of %d properties."), NumMatching, NumCompared));
	return true;
}

/**
 * KEB_RenamedOrRetypedPropertyConvertedOnLoad parity: a record level written for FEntityMetaDataKEBRetypedPropertySaved, read against
 * FEntityMetaDataKEBRetypedPropertyCurrent (the class as it is today), holds exactly what loading gives: a value loading converts holds the converted
 * value, and a value loading skips (a property renamed with no redirect, or a type loading cannot convert) keeps the default.
 */
IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FKEBRenamedOrRetypedPropertyConvertedOnLoadParityTest, FKEBRenamedOrRetypedPropertyTestBase, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".KnownEngineBehavior.RenamedOrRetypedPropertyConvertedOnLoadParity", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FKEBRenamedOrRetypedPropertyConvertedOnLoadParityTest::RunTest(const FString& Parameters)
{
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

	UScriptStruct* SavedStruct = FEntityMetaDataKEBRetypedPropertySaved::StaticStruct();
	UScriptStruct* CurrentStruct = FEntityMetaDataKEBRetypedPropertyCurrent::StaticStruct();

	// Loading, into the defaults.
	TArray<uint8> Bytes;
	{
		FObjectWriter Writer(Bytes);
		FStructuredArchiveFromArchive StructuredWriter(Writer);
		SavedStruct->SerializeTaggedProperties(StructuredWriter.GetSlot(), reinterpret_cast<uint8*>(&Saved), SavedStruct, nullptr);
	}
	FEntityMetaDataKEBRetypedPropertyCurrent Loaded;
	{
		FObjectReader Reader(Bytes);
		FStructuredArchiveFromArchive StructuredReader(Reader);
		CurrentStruct->SerializeTaggedProperties(StructuredReader.GetSlot(), reinterpret_cast<uint8*>(&Loaded), CurrentStruct, nullptr);
	}

	// The saved values written as a level of a generated struct with the saved fields
	// (UE::EntityMetaData::Record::EncodeStructDelta), read into the type of the same name with the current fields over
	// their defaults, as composing reads a level saved before its class changed. Every field holds what loading gives, a value
	// loading skips included (the default stays).
	{
		using namespace UE::EntityMetaData::Generated;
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
		const FString TypeName = MakeGeneratedStructName(TEXT("Test"), TEXT("RenamedOrRetypedPropertyParity"));
		const UScriptStruct* Before = MakeGeneratedStruct(TypeName, DuplicateFields(*SavedStruct));
		UTEST_NOT_NULL("The generated struct with the saved fields was made", Before);
		FInstancedStruct BeforeValue(Before);
		for (TFieldIterator<FProperty> It(Before); It; ++It)
		{
			const FProperty* Source = SavedStruct->FindPropertyByName(It->GetFName());
			It->CopyCompleteValue(It->ContainerPtrToValuePtr<void>(BeforeValue.GetMutableMemory()), Source->ContainerPtrToValuePtr<void>(&Saved));
		}
		FOverriddenPropertySet WriteOverrides;
		WriteOverrides.GetRootOverriddenPropertyNode().SetOperation(EOverriddenPropertyOperation::Replace);
		TArray<uint8> LevelBytes;
		UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables RecordTables;
		UTEST_TRUE("The level was written", EncodeStructDelta(*Before, BeforeValue.GetMutableMemory(), nullptr, WriteOverrides, RecordTables.Tables, LevelBytes));

		const UScriptStruct* After = MakeGeneratedStruct(TypeName, DuplicateFields(*CurrentStruct));
		UTEST_NOT_NULL("The generated struct with the current fields was made", After);
		const FEntityMetaDataKEBRetypedPropertyCurrent Defaults;
		FInstancedStruct Parent(After);
		for (TFieldIterator<FProperty> It(After); It; ++It)
		{
			const FProperty* Source = CurrentStruct->FindPropertyByName(It->GetFName());
			It->CopyCompleteValue(It->ContainerPtrToValuePtr<void>(Parent.GetMutableMemory()), Source->ContainerPtrToValuePtr<void>(&Defaults));
		}
		FInstancedStruct Generated(After);
		FOverriddenPropertySet ReadOverrides;
		UTEST_TRUE("The level reads into the current fields", DecodeStructDelta(*After, Parent.GetMemory(), LevelBytes, RecordTables.Tables, Generated.GetMutableMemory(), ReadOverrides));

		for (TFieldIterator<FProperty> It(CurrentStruct); It; ++It)
		{
			const FProperty* Field = After->FindPropertyByName(It->GetFName());
			if (!TestNotNull(FString::Printf(TEXT("%s: the generated struct has the field"), *It->GetName()), Field))
			{
				continue;
			}
			FString GeneratedText;
			FString LoadedText;
			Field->ExportTextItem_InContainer(GeneratedText, Generated.GetMemory(), nullptr, nullptr, PPF_None);
			It->ExportTextItem_InContainer(LoadedText, &Loaded, nullptr, nullptr, PPF_None);
			TestEqual(FString::Printf(TEXT("%s: the metadata holds what loading gives"), *It->GetName()), GeneratedText, LoadedText);
		}
	}
	return true;
}

/**
 * KEB_RedirectFromLivePropertyDependsOnSavedOrder canary: on a struct with int fields A, B, Old, X in this order and a property redirect
 * Old -> X registered on the struct, a value saved as {A, Old} reads Old's value into X (looked up: after A the expected property is B),
 * and a value saved as {B, Old} reads Old's value into Old (after B the expected property is Old: not looked up). Written and read by
 * the same struct (UStruct::SerializeTaggedProperties).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FKEBRedirectFromLivePropertyDependsOnSavedOrderTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".KnownEngineBehavior.RedirectFromLivePropertyDependsOnSavedOrder", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FKEBRedirectFromLivePropertyDependsOnSavedOrderTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Generated;
	using UE::EntityMetaData::Tests::KnownEngineBehaviors::Changed;

	const TCHAR* const FieldNames[] = { TEXT("A"), TEXT("B"), TEXT("Old"), TEXT("X") };
	const UScriptStruct* Type = MakeGeneratedStruct(MakeGeneratedStructName(TEXT("Test"), TEXT("RedirectFromLiveProperty")), [&FieldNames](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		for (const TCHAR* FieldName : FieldNames)
		{
			OutFields.Add(new FIntProperty(&InOwner, FieldName));
		}
	});
	UTEST_NOT_NULL("The struct was made", Type);
	auto Field = [Type](const TCHAR* Name) { return CastFieldChecked<FIntProperty>(Type->FindPropertyByName(Name)); };

	const FName PackageName = Type->GetOutermost()->GetFName();
	const TArray<FCoreRedirect> Redirects = { FCoreRedirect(ECoreRedirectFlags::Type_Property, FCoreRedirectObjectName(TEXT("Old"), Type->GetFName(), PackageName), FCoreRedirectObjectName(TEXT("X"), Type->GetFName(), PackageName)) };
	const TCHAR* const RedirectSource = TEXT("SceneGraph.EditorWorkflows.EntityMetaData.KnownEngineBehavior.RedirectFromLivePropertyDependsOnSavedOrder");

	// Saves the field named First (set to 1) and Old (set to 5), every other field at 0 as in the defaults, then reads the saved bytes back
	// with the redirect registered
	auto SaveAndLoad = [&](const TCHAR* First, int32& OutOld, int32& OutX)
	{
		FInstancedStruct Defaults(Type);
		FInstancedStruct Saved(Type);
		Field(First)->SetPropertyValue_InContainer(Saved.GetMutableMemory(), 1);
		Field(TEXT("Old"))->SetPropertyValue_InContainer(Saved.GetMutableMemory(), 5);
		TArray<uint8> Bytes;
		{
			FObjectWriter Writer(Bytes);
			FStructuredArchiveFromArchive StructuredWriter(Writer);
			Type->SerializeTaggedProperties(StructuredWriter.GetSlot(), static_cast<uint8*>(Saved.GetMutableMemory()), const_cast<UScriptStruct*>(Type), static_cast<uint8*>(Defaults.GetMutableMemory()));
		}
		FCoreRedirects::AddRedirectList(Redirects, RedirectSource);
		FInstancedStruct Loaded(Type);
		{
			FObjectReader Reader(Bytes);
			FStructuredArchiveFromArchive StructuredReader(Reader);
			Type->SerializeTaggedProperties(StructuredReader.GetSlot(), static_cast<uint8*>(Loaded.GetMutableMemory()), const_cast<UScriptStruct*>(Type), static_cast<uint8*>(Defaults.GetMutableMemory()));
		}
		FCoreRedirects::RemoveRedirectList(Redirects, RedirectSource);
		OutOld = Field(TEXT("Old"))->GetPropertyValue_InContainer(Loaded.GetMemory());
		OutX = Field(TEXT("X"))->GetPropertyValue_InContainer(Loaded.GetMemory());
	};

	int32 Old = 0;
	int32 X = 0;
	SaveAndLoad(TEXT("A"), Old, X);
	AddInfo(FString::Printf(TEXT("Saved {A, Old}: Old %d, X %d."), Old, X));
	if (Old != 0 || X != 5)
	{
		AddError(Changed(TEXT("KEB_RedirectFromLivePropertyDependsOnSavedOrder")) + FString::Printf(TEXT(": saved {A, Old}, Old is %d and X %d; expected the redirect applied (Old 0, X 5)."), Old, X));
	}
	SaveAndLoad(TEXT("B"), Old, X);
	AddInfo(FString::Printf(TEXT("Saved {B, Old}: Old %d, X %d."), Old, X));
	if (Old != 5 || X != 0)
	{
		AddError(Changed(TEXT("KEB_RedirectFromLivePropertyDependsOnSavedOrder")) + FString::Printf(TEXT(": saved {B, Old}, Old is %d and X %d; expected the redirect skipped (Old 5, X 0)."), Old, X));
	}
	return true;
}

namespace UE::EntityMetaData::Tests::RecordPathKeyProbe
{

using UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables;

static FEntityMetaDataProbeNativePath MakeKey(FEntityMetaDataProbeNativePath*, TConstArrayView<TPair<FName, FName>> InSegments)
{
	FEntityMetaDataProbeNativePath Path;
	for (const TPair<FName, FName>& Segment : InSegments)
	{
		Path.Segments.Add({ Segment.Key, Segment.Value });
	}
	return Path;
}

static FEntityMetaDataProbeTaggedPath MakeKey(FEntityMetaDataProbeTaggedPath*, TConstArrayView<TPair<FName, FName>> InSegments)
{
	FEntityMetaDataProbeTaggedPath Path;
	for (const TPair<FName, FName>& Segment : InSegments)
	{
		FEntityMetaDataProbeTaggedSegment& Added = Path.Segments.AddDefaulted_GetRef();
		Added.Field = Segment.Key;
		Added.Element = Segment.Value;
	}
	return Path;
}

static FEntityMetaDataRecordPath MakeKey(FEntityMetaDataRecordPath*, TConstArrayView<TPair<FName, FName>> InSegments)
{
	FEntityMetaDataRecordPath Path;
	for (const TPair<FName, FName>& Segment : InSegments)
	{
		Path = Path.Join(Segment.Key, Segment.Value);
	}
	return Path;
}

static FString MakeKey(FString*, TConstArrayView<TPair<FName, FName>> InSegments)
{
	TStringBuilder<256> Text;
	for (int32 Index = 0; Index < InSegments.Num(); ++Index)
	{
		if (Index > 0)
		{
			Text << TEXT('.');
		}
		InSegments[Index].Key.AppendString(Text);
		if (!InSegments[Index].Value.IsNone())
		{
			Text << TEXT('[');
			InSegments[Index].Value.AppendString(Text);
			Text << TEXT(']');
		}
	}
	return FString(Text.ToView());
}

template<typename HeaderType>
static const FMapProperty& GetMap()
{
	return *CastFieldChecked<FMapProperty>(HeaderType::StaticStruct()->FindPropertyByName(TEXT("SubObjects")));
}

template<typename HeaderType, typename KeyType>
static void SetOperation(const KeyType& InKey, EOverriddenPropertyOperation InOperation, FOverriddenPropertySet& InOutOverrides)
{
	const FMapProperty& Map = GetMap<HeaderType>();
	FOverriddenPropertyNode& Root = InOutOverrides.GetRootOverriddenPropertyNode();
	if (Root.GetOperation() == EOverriddenPropertyOperation::None)
	{
		Root.SetOperation(EOverriddenPropertyOperation::Modified);
	}
	FOverriddenPropertyNode* MapNode = Root.FindNode(FOverriddenPropertyNodeID(&Map));
	if (MapNode == nullptr)
	{
		MapNode = InOutOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, Root, FOverriddenPropertyNodeID(&Map));
	}
	InOutOverrides.RestoreSubPropertyOperation(InOperation, *MapNode, FOverriddenPropertyNodeID::FromMapKey(Map.KeyProp, &InKey));
}

template<typename HeaderType, typename KeyType>
static EOverriddenPropertyOperation GetOperation(const FOverriddenPropertySet& InOverrides, const KeyType& InKey)
{
	const FMapProperty& Map = GetMap<HeaderType>();
	const FOverriddenPropertyNode* MapNode = InOverrides.GetRootOverriddenPropertyNode().FindNode(FOverriddenPropertyNodeID(&Map));
	const FOverriddenPropertyNode* KeyNode = MapNode != nullptr ? MapNode->FindNode(FOverriddenPropertyNodeID::FromMapKey(Map.KeyProp, &InKey)) : nullptr;
	return KeyNode != nullptr ? KeyNode->GetOperation() : EOverriddenPropertyOperation::None;
}

/** Encodes InLevel over InParent with InOverrides into OutTables (fresh); returns the bytes. */
template<typename HeaderType>
static bool Encode(HeaderType& InLevel, const HeaderType& InParent, FOverriddenPropertySet& InOverrides, TArray<uint8>& OutBytes, FTestRecordTables& OutTables)
{
	return Record::EncodeStructDelta(*HeaderType::StaticStruct(), &InLevel, &InParent, InOverrides, OutTables.Tables, OutBytes);
}

/** A check of a case: an error when the case is expected to round-trip (bInChecked), else an information line saying what was seen. */
static bool Check(FAutomationTestBase& InTest, bool bInChecked, const FString& InWhat, bool bInValue)
{
	if (bInChecked)
	{
		return InTest.TestTrue(*InWhat, bInValue);
	}
	InTest.AddInfo(FString::Printf(TEXT("%s: %s"), *InWhat, bInValue ? TEXT("yes") : TEXT("no")));
	return bInValue;
}

template<typename HeaderType>
static bool RunCase(FAutomationTestBase& InTest, const TCHAR* InKind, bool bInLongKey, bool bInChecked)
{
	using KeyType = typename TDecay<decltype(DeclVal<HeaderType>().SubObjects)>::Type::KeyType;

	const FName Tan(TEXT("Tan"));
	const FName Dirt(TEXT("Dirt"));
	const FName Details(TEXT("Details"));
	const FName Detail12(TEXT("Detail"), 13); // displayed "Detail_12"
	const FName Detail7(TEXT("Detail"), 8);   // displayed "Detail_7"
	// Two names of 600 characters: the joined path is 1201 characters, over NAME_SIZE (1024); each name alone fits
	const FName LongSlot(*FString::ChrN(600, TEXT('S')));
	const FName LongParam(*FString::ChrN(600, TEXT('P')));

	const KeyType KeyTan = MakeKey((KeyType*)nullptr, { { Tan, NAME_None } });
	const KeyType KeyTanDirt = MakeKey((KeyType*)nullptr, { { Tan, NAME_None }, { Dirt, NAME_None } });
	const KeyType KeyDetail12 = MakeKey((KeyType*)nullptr, { { Details, Detail12 } });
	const KeyType KeyDetail7 = MakeKey((KeyType*)nullptr, { { Details, Detail7 } });
	const KeyType KeyLong = MakeKey((KeyType*)nullptr, { { LongSlot, NAME_None }, { LongParam, NAME_None } });
	const KeyType KeyTanDirtOtherCase = MakeKey((KeyType*)nullptr, { { FName(TEXT("tan")), NAME_None }, { FName(TEXT("DIRT")), NAME_None } });

	// Parent level: Tan, Tan.Dirt, Details[Detail_12]
	HeaderType Parent;
	for (const KeyType* Key : { &KeyTan, &KeyTanDirt, &KeyDetail12 })
	{
		Parent.SubObjects.Add(*Key).SubObjectNameChain = { FName(TEXT("ParentObject")) };
	}

	// This level: removes Details[Detail_12], modifies Tan.Dirt, adds Details[Detail_7] (and the long key in identifier mode 2)
	HeaderType Level = Parent;
	Level.SubObjects.Remove(KeyDetail12);
	Level.SubObjects[KeyTanDirt].bValuesOnly = true;
	Level.SubObjects.Add(KeyDetail7).SubObjectNameChain = { FName(TEXT("NewObject")) };
	FOverriddenPropertySet Overrides;
	SetOperation<HeaderType>(KeyDetail12, EOverriddenPropertyOperation::Remove, Overrides);
	SetOperation<HeaderType>(KeyTanDirt, EOverriddenPropertyOperation::Modified, Overrides);
	SetOperation<HeaderType>(KeyDetail7, EOverriddenPropertyOperation::Add, Overrides);
	if (bInLongKey)
	{
		Level.SubObjects.Add(KeyLong).SubObjectNameChain = { FName(TEXT("LongObject")) };
		SetOperation<HeaderType>(KeyLong, EOverriddenPropertyOperation::Add, Overrides);
	}

	// Two saves of the same value with fresh tables: same bytes, same names
	TArray<uint8> Bytes1;
	TArray<uint8> Bytes2;
	FTestRecordTables Tables1;
	FTestRecordTables Tables2;
	FOverriddenPropertySet Overrides2 = Overrides;
	HeaderType Level2 = Level;
	if (!Check(InTest, bInChecked, FString::Printf(TEXT("%s: written"), InKind), Encode(Level, Parent, Overrides, Bytes1, Tables1)))
	{
		return false;
	}
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: written again"), InKind), Encode(Level2, Parent, Overrides2, Bytes2, Tables2));
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: two saves give the same bytes"), InKind), Bytes1 == Bytes2);
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: two saves give the same names"), InKind), Tables1.NameTable == Tables2.NameTable);

	// No joined path in the names table (no name holds a '.'), except the text key, which the table never sees
	for (const FName Name : Tables1.NameTable)
	{
		Check(InTest, bInChecked, FString::Printf(TEXT("%s: name '%s' is not a joined path"), InKind, *Name.ToString().Left(80)), !(Name.ToString().Contains(TEXT("."))));
	}

	// Read back over the parent
	HeaderType Read;
	FOverriddenPropertySet ReadOverrides;
	const Record::FRecordTables ReadTables(TConstArrayView<FName>(Tables1.NameTable), TConstArrayView<FSoftObjectPath>(Tables1.AssetPathTable));
	if (!Check(InTest, bInChecked, FString::Printf(TEXT("%s: read"), InKind), Record::DecodeStructDelta(*HeaderType::StaticStruct(), &Parent, Bytes1, ReadTables, &Read, ReadOverrides)))
	{
		return false;
	}
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: entry count"), InKind), Read.SubObjects.Num() == Level.SubObjects.Num());
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: removed entry gone"), InKind), !(Read.SubObjects.Contains(KeyDetail12)));
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: inherited entry kept"), InKind), Read.SubObjects.Contains(KeyTan));
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: modified entry value"), InKind), Read.SubObjects.Contains(KeyTanDirt) && Read.SubObjects[KeyTanDirt].bValuesOnly);
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: added entry value"), InKind), Read.SubObjects.Contains(KeyDetail7) && Read.SubObjects[KeyDetail7].SubObjectNameChain == TArray<FName>{ FName(TEXT("NewObject")) });
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: Remove restored"), InKind), GetOperation<HeaderType>(ReadOverrides, KeyDetail12) == EOverriddenPropertyOperation::Remove);
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: Modified restored"), InKind), GetOperation<HeaderType>(ReadOverrides, KeyTanDirt) == EOverriddenPropertyOperation::Modified);
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: Add restored"), InKind), GetOperation<HeaderType>(ReadOverrides, KeyDetail7) == EOverriddenPropertyOperation::Add);
	// Case-insensitive, as names compare: the map and the override set find "tan.DIRT"
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: map lookup ignores case"), InKind), Read.SubObjects.Contains(KeyTanDirtOtherCase));
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: operation lookup ignores case"), InKind), GetOperation<HeaderType>(ReadOverrides, KeyTanDirtOtherCase) == EOverriddenPropertyOperation::Modified);
	if (bInLongKey)
	{
		Check(InTest, bInChecked, FString::Printf(TEXT("%s: key of 1201 characters read back"), InKind), Read.SubObjects.Contains(KeyLong));
		Check(InTest, bInChecked, FString::Printf(TEXT("%s: its Add restored"), InKind), GetOperation<HeaderType>(ReadOverrides, KeyLong) == EOverriddenPropertyOperation::Add);
	}

	// Saving the read value again with the read operations gives the same bytes (read then save is stable)
	TArray<uint8> Bytes3;
	FTestRecordTables Tables3;
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: read value written"), InKind), Encode(Read, Parent, ReadOverrides, Bytes3, Tables3));
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: read then written: same bytes"), InKind), Bytes3 == Bytes1);
	Check(InTest, bInChecked, FString::Printf(TEXT("%s: read then written: same names"), InKind), Tables3.NameTable == Tables1.NameTable);
	InTest.AddInfo(FString::Printf(TEXT("%s: %d bytes, %d names"), InKind, Bytes1.Num(), Tables1.NameTable.Num()));
	return true;
}

} // namespace UE::EntityMetaData::Tests::RecordPathKeyProbe

/**
 * Whether a map keyed by a path of segments round-trips through the engine's map delta (ExperimentalOverridableLogic, the delta
 * FEntityMetaDataSavedComponentHeader::SubObjects is written with), for three key kinds: a struct with a native serializer and dotted export
 * text, the same struct with tagged properties, and the path's text (FString); then the saved header itself
 * (FEntityMetaDataSavedComponentHeader, keyed by FEntityMetaDataRecordPath).
 *
 * Why: the override set identifies a map key by its export text (FOverriddenPropertyNodeID::FromMapKey) and finds it again by importing
 * that text (ToMapKey, ToMapInternalIndex): a key whose text does not import back to an equal key would drop its operations on save.
 *
 * The tagged struct key is reported only (information lines): its operations are not restored on read.
 *
 * Checked per kind: Add, Remove and Modified entries are written and read back with their operations; two saves give the same bytes and
 * names; no name of the record's name table is a joined path; lookups ignore case as names compare; a key whose text is 1201 characters
 * (two names of 600) round-trips in identifier mode 2.
 *
 * The canary of KEB_OverrideMapKeyTextBecomesOneName (EntityMetaDataKnownEngineBehaviors.h). Automatic tier: in memory only, it saves no
 * package and runs in well under a second.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordPathKeyProbeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Probes.RecordPathMapKey", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordPathKeyProbeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::RecordPathKeyProbe;

	// Outside identifier mode 2 the override set turns a key's text into one FName (FOverriddenPropertyNodeID(FString)): a 1201-character
	// key would hit the FName length check, so that case runs in mode 2 only
	const IConsoleVariable* Mode = IConsoleManager::Get().FindConsoleVariable(TEXT("OverridableSerializationLogic.UseNewIdentifier"));
	const bool bLongKey = Mode != nullptr && Mode->GetInt() == 2;
	if (!bLongKey)
	{
		AddWarning(TEXT("OverridableSerializationLogic.UseNewIdentifier is not 2: the long key case is skipped."));
	}
	RunCase<FEntityMetaDataProbeNativeKeyHeader>(*this, TEXT("Native struct key"), bLongKey, /*bInChecked*/ true);
	RunCase<FEntityMetaDataSavedComponentHeader>(*this, TEXT("Saved header (FEntityMetaDataRecordPath key)"), bLongKey, /*bInChecked*/ true);
	RunCase<FEntityMetaDataProbeStringKeyHeader>(*this, TEXT("FString key"), bLongKey, /*bInChecked*/ true);
	// Reported only: measured, the Add, Remove and Modified operations of a tagged struct key are not restored on read, which is one reason
	// the saved key is a struct with a native serializer and its own export text
	RunCase<FEntityMetaDataProbeTaggedKeyHeader>(*this, TEXT("Tagged struct key"), bLongKey, /*bInChecked*/ false);
	return true;
}

namespace UE::EntityMetaData::Tests::AssetSaveProbe
{

/** The source of the probe mesh: the tests' truck mesh. */
static const TCHAR* SourceMesh = TEXT("/VerseContent/EntityMetaDataTests/SM_TestTruck.SM_TestTruck");
/**
 * The probe mesh: in the VerseContent plugin (Verse generates a class only for an asset of a plugin with Verse asset reflection), in a
 * folder of its own outside the test's content folder (a /Game asset gets no class). Made from the source mesh by each run, and deleted, with
 * its folder and a Verse build, at the start (what an earlier run left) and at the end of the test (DeleteVerseReflectedTestAsset).
 */
static const TCHAR* ProbeMeshPackage = TEXT("/VerseContent/EntityMetaDataAssetSaveProbe/SM_AssetSaveProbe");
static const TCHAR* ProbeMeshName = TEXT("SM_AssetSaveProbe");
/** What Place sets the probe mesh's slot 0 to: the tests' second material. */
static const TCHAR* NewSlotMaterial = UE::EntityMetaData::Tests::Content::Assets::SecondMaterialPath;

static bool SavePackageToDisk(UPackage& InPackage)
{
	const FString Filename = FPackageName::LongPackageNameToFilename(InPackage.GetName(), InPackage.ContainsMap() ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension());
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	return UPackage::SavePackage(&InPackage, nullptr, *Filename, Args);
}

static UStaticMesh* LoadProbeMesh()
{
	return LoadObject<UStaticMesh>(nullptr, *FString::Printf(TEXT("%s.%s"), ProbeMeshPackage, ProbeMeshName));
}

/**
 * The mesh_component class Verse generated for the probe mesh, when the class exists. The class name is the probe mesh's package path
 * without the mount point, with '-' for '/': EntityMetaDataAssetSaveProbe-SM_AssetSaveProbe (so another mesh of the same name in another
 * folder has a class of its own).
 */
static UClass* FindGeneratedClass()
{
	FString BelowMount = ProbeMeshPackage;
	BelowMount.RightChopInline(BelowMount.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1) + 1);
	const FString ClassName = BelowMount.Replace(TEXT("/"), TEXT("-"));
	for (TObjectIterator<UClass> It; It; ++It)
	{
		if (It->IsChildOf(verse::mesh_component::StaticClass()) && It->GetName() == ClassName && !It->HasAnyClassFlags(CLASS_NewerVersionExists))
		{
			return *It;
		}
	}
	return nullptr;
}

/** Slot 0 as the live component draws it: the material, or the parent of the MID it draws (as GetMetaDataSlot0 gives the metadata's). */
static UMaterialInterface* GetLiveSlot0(const verse::mesh_component& InMesh)
{
	TArray<TObjectPtr<UMaterialInterface>> Live;
	InMesh.GetUEMaterials(Live);
	UMaterialInterface* Drawn = Live.IsValidIndex(0) ? Live[0].Get() : nullptr;
	if (const UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Drawn))
	{
		Drawn = MID->Parent;
	}
	return Drawn;
}

/** Slot 0 as the live component draws it, as its generated class defaults it, and as the mesh asset assigns it. */
static FString DescribeLiveSlot(const verse::mesh_component& InMesh, const UStaticMesh& InAsset)
{
	TArray<TObjectPtr<UMaterialInterface>> Live;
	InMesh.GetUEMaterials(Live);
	const verse::mesh_component* Defaults = Cast<verse::mesh_component>(InMesh.GetClass()->GetDefaultObject());
	TArray<TObjectPtr<UMaterialInterface>> ClassDefaults;
	if (Defaults != nullptr)
	{
		Defaults->GetUEMaterials(ClassDefaults);
	}
	return FString::Printf(TEXT("live slot 0 '%s', class default slot 0 '%s', asset slot 0 '%s'"), *GetPathNameSafe(Live.IsValidIndex(0) ? Live[0].Get() : nullptr), *GetPathNameSafe(ClassDefaults.IsValidIndex(0) ? ClassDefaults[0].Get() : nullptr), *GetPathNameSafe(InAsset.GetMaterial(0)));
}

/** The first mesh component of an entity. */
static verse::mesh_component* FindMesh(const verse::entity& InEntity)
{
	for (TNonNullPtr<verse::component> Candidate : InEntity.GetComponents())
	{
		if (verse::mesh_component* Mesh = Cast<verse::mesh_component>(static_cast<verse::component*>(Candidate)))
		{
			return Mesh;
		}
	}
	return nullptr;
}

/**
 * Slot 0 as the metadata draws it for an entity of a world: the material, or the parent of the MID the metadata builds. Null when the
 * metadata reads no material values for the entity (no node, no record, or a record without material values).
 */
static UMaterialInterface* GetMetaDataSlot0(const UE::EntityMetaData::FEntityMetaDataStore& InStore, const verse::entity& InEntity, UStaticMesh& InAsset)
{
	// Read through the entity's node of a resolved entity tree of the store
	const TUniquePtr<UE::EntityMetaData::Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(InStore, UEntityClassMetaData::Get());
	const UE::EntityMetaData::Read::FResolvedEntityId Node = Tree->FindByStoreEntity(InStore.FindEntity(FSoftObjectPath(&InEntity)));
	TArray<TObjectPtr<UMaterialInterface>> Rebuilt;
	{
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		if (const FEntityMetaDataComposedRecord* Record = Node.IsSet() ? UE::EntityMetaData::Read::FindComposedRecord(*Tree, Node) : nullptr)
		{
			UE::EntityMetaData::Tests::Utils::BuildRecordMaterials(*Record, InAsset, nullptr, Rebuilt);
		}
	}
	// BuildMaterialInstances sizes its output to the slots: empty means nothing was read, never the asset's own material by default
	if (Rebuilt.IsEmpty())
	{
		return nullptr;
	}
	UMaterialInterface* Drawn = Rebuilt[0] != nullptr ? Rebuilt[0].Get() : InAsset.GetMaterial(0);
	if (const UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Drawn))
	{
		Drawn = MID->Parent;
	}
	return Drawn;
}

} // namespace UE::EntityMetaData::Tests::AssetSaveProbe

/**
 * Probe: does a placed mesh follow a change to the slot material of its mesh asset once the asset is saved, and once the asset's Verse
 * class is generated again (by a Verse build in the session, or at the next start)? The probe runs its steps Author, Place and Check in one
 * session, each step started as a new editor process would: the session is reset between two steps
 * (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep) and, after Author, a Verse build generates the probe mesh's class as the next
 * start would.
 *
 * Author copies the tests' truck mesh to the probe mesh asset SM_AssetSaveProbe under /VerseContent/EntityMetaDataAssetSaveProbe, so
 * Verse generates a mesh class for the probe mesh on the next start (here: the Verse build after Author).
 *
 * Place puts an entity AssetSaveProbe with the probe mesh's class on the truck map (generated in the test's own content folder,
 * PrepareTruckMap) and saves the map. Place then changes the probe mesh's slot 0 material to M_TestSecond, saves the mesh, and
 * reports what the placed mesh draws in that session (expected: still the old material). Place then builds Verse in that session, as the
 * editor's Build Verse Code does (the build generates the asset classes again from the saved asset's data), and reports what the placed
 * mesh and the metadata draw (expected: both the new material).
 *
 * Check (after the reset) loads the map and reports what the placed mesh draws (expected: the new material) and what the metadata
 * rebuilds.
 *
 * The probe mesh (ProbeMeshPackage) is deleted at the start and at the end; the truck map is deleted with the test's folder. Place and
 * Check are the canary for KEB_MeshAssetChangeNeedsClassRegeneration in EntityMetaDataKnownEngineBehaviors.h.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataAssetSaveProbeTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Probe.AssetSaveRegeneration", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataAssetSaveProbeTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::AssetSaveProbe;
	// The asset registry reports the probe mesh's file, which the test's saves wrote, as modified on disk after its package was marked deleted
	// in the editor (DeleteVerseReflectedTestAsset deletes the probe mesh, FAssetRegistryModule::AssetDeleted); the directory watcher decides
	// when it sees the file, so any number
	AddExpectedMessagePlain(TEXT("package was marked as deleted in editor, but has been modified on disk"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("AssetSaveRegeneration"));
	UE::EntityMetaData::Tests::Content::FTruckMapContent Truck;
	if (!UE::EntityMetaData::Tests::Content::PrepareTruckMap(*this, TestContent.GetPackagePath(), Truck))
	{
		return true;
	}
	// The probe mesh an earlier run left (an editor that crashed or was ended), then this run's, once the last step's reset is done
	if (!UE::EntityMetaData::Tests::Utils::DeleteVerseReflectedTestAsset(*this, ProbeMeshPackage))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		UE::EntityMetaData::Tests::Utils::DeleteVerseReflectedTestAsset(*this, ProbeMeshPackage);
	};

	const auto RunStep = [&](const FString& Step) -> bool
	{
		if (Step == TEXT("Author"))
		{
			UStaticMesh* Source = LoadObject<UStaticMesh>(nullptr, SourceMesh);
			UTEST_NOT_NULL("The source mesh loads", Source);
			UPackage* Package = CreatePackage(ProbeMeshPackage);
			UStaticMesh* Copy = DuplicateObject<UStaticMesh>(Source, Package, FName(ProbeMeshName));
			UTEST_NOT_NULL("The mesh was copied", Copy);
			Copy->SetFlags(RF_Public | RF_Standalone);
			FAssetRegistryModule::AssetCreated(Copy);
			UTEST_TRUE("The probe mesh was saved", SavePackageToDisk(*Package));
			AddInfo(FString::Printf(TEXT("Probe mesh slot 0 '%s' (%d slots)."), *GetPathNameSafe(Copy->GetMaterial(0)), Copy->GetStaticMaterials().Num()));
			return true;
		}

		if (Step == TEXT("Place"))
		{
			UClass* Generated = FindGeneratedClass();
			UTEST_NOT_NULL("Verse generated a mesh class for the probe mesh on this start", Generated);
			UStaticMesh* Mesh = LoadProbeMesh();
			UTEST_NOT_NULL("The probe mesh loads", Mesh);

			// Placed on the truck map of the test's folder
			FEditorFileUtils::LoadMap(Truck.MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
			UWorld* World = GEditor->GetEditorWorldContext().World();
			UTEST_NOT_NULL("The truck map loaded", World);
			verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			verse::entity* Entity = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(TEXT("AssetSaveProbe")));
			UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Entity);
			verse::mesh_component* Component = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, Generated));
			UTEST_NOT_NULL("The probe mesh component was created", Component);
			// With the entity's own package, when the map keeps its entities in packages of their own
			TArray<UPackage*> Packages = { World->GetPackage() };
			Packages.AddUnique(Entity->GetPackage());
			UTEST_TRUE("The probe map was saved", UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ false));
			AddInfo(FString::Printf(TEXT("[Place, before the asset edit] %s"), *DescribeLiveSlot(*Component, *Mesh)));
			UMaterialInterface* OldMaterial = GetLiveSlot0(*Component);
			UTEST_NOT_NULL("Before the asset edit, the placed mesh draws a material in slot 0", OldMaterial);

			UMaterialInterface* NewMaterial = LoadObject<UMaterialInterface>(nullptr, NewSlotMaterial);
			UTEST_NOT_NULL("The new slot material loads", NewMaterial);
			UTEST_TRUE("The new slot material is not the one slot 0 draws", NewMaterial != OldMaterial);
			Mesh->Modify();
			Mesh->GetStaticMaterials()[0].MaterialInterface = NewMaterial;
			Mesh->PostEditChange();
			UTEST_TRUE("The probe mesh was saved with its new slot material", SavePackageToDisk(*Mesh->GetPackage()));
			AddInfo(FString::Printf(TEXT("[Place, after saving the asset, same session] %s; generated class now '%s'"), *DescribeLiveSlot(*Component, *Mesh), *GetPathNameSafe(FindGeneratedClass())));
			TestTrue(TEXT("Known engine behavior KEB_MeshAssetChangeNeedsClassRegeneration changed: see EntityMetaDataKnownEngineBehaviors.h (the placed mesh follows the saved asset in the same session)"), GetLiveSlot0(*Component) == OldMaterial);

			// A Verse build in this session, after the asset registry has read the saved mesh again (the build reads the slots from the saved mesh)
			IAssetRegistry::GetChecked().ScanFilesSynchronous({ FPackageName::LongPackageNameToFilename(ProbeMeshPackage, FPackageName::GetAssetPackageExtension()) }, /*bForceRescan*/ true);
			ISolarisLoadCompilerModule::FBuildParams BuildParams;
			BuildParams.BuildMode = ISolarisLoadCompilerModule::EBuildMode::All;
			const TSharedPtr<FSolBuildResults> BuildResults = ISolarisLoadCompilerModule::Get().RequestRebuild(BuildParams);
			UTEST_TRUE("Verse was built in this session", BuildResults.IsValid() && BuildResults->bSuccess && !BuildResults->HasBuildFailures());
			// Found again on the entity, in case the build replaced the component
			const verse::mesh_component* AfterBuild = FindMesh(*Entity);
			UTEST_NOT_NULL("The probe entity still has its mesh after the build", AfterBuild);
			AddInfo(FString::Printf(TEXT("[Place, after a Verse build, same session] %s; generated class now '%s'; component %s"), *DescribeLiveSlot(*AfterBuild, *Mesh), *GetPathNameSafe(FindGeneratedClass()), AfterBuild != Component ? TEXT("replaced by the build") : TEXT("kept")));
			TestTrue(TEXT("Known engine behavior KEB_MeshAssetChangeNeedsClassRegeneration changed: see EntityMetaDataKnownEngineBehaviors.h (after a Verse build in the session the placed mesh does not draw the saved asset's material)"), GetLiveSlot0(*AfterBuild) == NewMaterial);
			UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
			UTEST_NOT_NULL("The probe map has entity metadata", WorldMetaData);
			WorldMetaData->Refresh();
			UMaterialInterface* MetaDataSlot0 = GetMetaDataSlot0(WorldMetaData->GetStore(), *Entity, *Mesh);
			AddInfo(FString::Printf(TEXT("[Place, after a Verse build, same session] metadata draws slot 0 '%s'"), *GetPathNameSafe(MetaDataSlot0)));
			TestTrue(TEXT("After a Verse build in the session, the metadata draws what the placed mesh draws"), MetaDataSlot0 == GetLiveSlot0(*AfterBuild));
			return true;
		}

		if (Step == TEXT("Check"))
		{
			FEditorFileUtils::LoadMap(Truck.MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
			UWorld* World = GEditor->GetEditorWorldContext().World();
			UStaticMesh* Mesh = LoadProbeMesh();
			UTEST_NOT_NULL("The probe mesh loads", Mesh);
			UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
			UTEST_NOT_NULL("The probe map has entity metadata", WorldMetaData);
			WorldMetaData->Refresh();
			const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
			const verse::entity* Entity = nullptr;
			for (TObjectIterator<verse::entity> It; It && Entity == nullptr; ++It)
			{
				// By world rather than package: a new map may keep its entities in packages of their own.
				if (It->GetTypedOuter<UWorld>() == World && !It->IsTemplate() && It->GetName().StartsWith(TEXT("AssetSaveProbe")))
				{
					Entity = *It;
				}
			}
			if (Entity == nullptr)
			{
				for (TObjectIterator<verse::entity> It; It; ++It)
				{
					if (!It->IsTemplate())
					{
						AddInfo(FString::Printf(TEXT("[Check] entity in memory: '%s' (world '%s')"), *It->GetPathName(), *GetPathNameSafe(It->GetTypedOuter<UWorld>())));
					}
				}
			}
			UTEST_NOT_NULL("The probe entity loaded", Entity);
			const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = Store.FindEntity(FSoftObjectPath(Entity));
			UTEST_TRUE("The probe entity is in the metadata", StoreEntityId.IsSet());
			const verse::mesh_component* Component = nullptr;
			for (TNonNullPtr<verse::component> Candidate : Entity->GetComponents())
			{
				Component = Component != nullptr ? Component : Cast<verse::mesh_component>(static_cast<verse::component*>(Candidate));
			}
			UTEST_NOT_NULL("The probe entity loaded with its mesh", Component);
			AddInfo(FString::Printf(TEXT("[Check, fresh start] %s"), *DescribeLiveSlot(*Component, *Mesh)));
			TestTrue(TEXT("Known engine behavior KEB_MeshAssetChangeNeedsClassRegeneration changed: see EntityMetaDataKnownEngineBehaviors.h (after a restart the placed mesh does not draw the saved asset's material)"), GetLiveSlot0(*Component) == LoadObject<UMaterialInterface>(nullptr, NewSlotMaterial));

			AddInfo(FString::Printf(TEXT("[Check, fresh start] metadata draws slot 0 '%s'"), *GetPathNameSafe(GetMetaDataSlot0(Store, *Entity, *Mesh))));
			return true;
		}

		AddError(FString::Printf(TEXT("Unknown step '%s': use Author, Place or Check."), *Step));
		return false;
	};

	// Each step starts as a new editor process would (ResetSessionForNextStep: the test's content and its external packages unloaded); after
	// Author, a Verse build in the session generates the probe mesh's class, as the next start would
	const FString MeshFile = FPackageName::LongPackageNameToFilename(ProbeMeshPackage, FPackageName::GetAssetPackageExtension());
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { TestContent.GetPackagePath() },
	};
	bool bPassed = RunStep(TEXT("Author"));
	bPassed = bPassed && UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, MeshFile);
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, TEXT("AssetSaveRegeneration after Author"));
	bPassed = bPassed && RunStep(TEXT("Place"));
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, TEXT("AssetSaveRegeneration after Place"));
	bPassed = bPassed && RunStep(TEXT("Check"));
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, TEXT("AssetSaveRegeneration after Check"));
	return bPassed;
}

namespace UE::EntityMetaData::Tests::SlotRenameProbe
{

/** The source of the probe mesh: the tests' truck mesh, four slots. */
static const TCHAR* SourceMesh = TEXT("/VerseContent/EntityMetaDataTests/SM_TestTruck.SM_TestTruck");
/**
 * The probe mesh: in the VerseContent plugin (Verse generates a class only for an asset of a plugin with Verse asset reflection), in a
 * folder of its own outside the test's content folder (a /Game asset gets no class). Made from the source mesh by the Author step, and
 * deleted, with its folder and a Verse build, at the start (what an earlier run left) and at the end of the test
 * (DeleteVerseReflectedTestAsset).
 */
static const TCHAR* ProbeMeshPackage = TEXT("/VerseContent/EntityMetaDataSlotRenameProbe/SM_SlotRenameProbe");
static const TCHAR* ProbeMeshName = TEXT("SM_SlotRenameProbe");
static const TCHAR* ProbeEntityName = TEXT("SlotRenameProbe");

/**
 * Every slot of the probe mesh is renamed to this prefix plus its index by Author (ProbeSlot0, ProbeSlot1, ...), so each slot gets a field
 * whatever name the source mesh gives it (KEB_NonIdentifierSlotsGetNoField).
 */
static const TCHAR* SlotNamePrefix = TEXT("ProbeSlot");

/** What Place renames the overridden slot to. */
static const TCHAR* RenamedSuffix = TEXT("_Renamed");

/** The first material a slot is replaced with, unless that material is already the slot's own; then the test material (GetTestMaterial). */
static const TCHAR* const FirstOverrideMaterial = UE::EntityMetaData::Tests::Content::Assets::SecondMaterialPath;

/** What Place hands to Check: the two overridden slots and the material each was replaced with. */
struct FProbeState
{
	FName SlotA;
	FString OverrideA;
	FName SlotB;
	FString OverrideB;
};

static bool SavePackageToDisk(UPackage& InPackage)
{
	const FString Filename = FPackageName::LongPackageNameToFilename(InPackage.GetName(), InPackage.ContainsMap() ? FPackageName::GetMapPackageExtension() : FPackageName::GetAssetPackageExtension());
	FSavePackageArgs Args;
	Args.TopLevelFlags = RF_Public | RF_Standalone;
	return UPackage::SavePackage(&InPackage, nullptr, *Filename, Args);
}

static UStaticMesh* LoadProbeMesh()
{
	return LoadObject<UStaticMesh>(nullptr, *FString::Printf(TEXT("%s.%s"), ProbeMeshPackage, ProbeMeshName));
}

/**
 * The mesh_component class Verse generated for the probe mesh at this start, when it exists: its name is the probe's package path below its
 * mount with '-' for '/' (another mesh of the same name elsewhere has a class of its own).
 */
static UClass* FindGeneratedClass()
{
	FString BelowMount = ProbeMeshPackage;
	BelowMount.RightChopInline(BelowMount.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1) + 1);
	const FString ClassName = BelowMount.Replace(TEXT("/"), TEXT("-"));
	for (TObjectIterator<UClass> It; It; ++It)
	{
		if (It->IsChildOf(verse::mesh_component::StaticClass()) && It->GetName() == ClassName && !It->HasAnyClassFlags(CLASS_NewerVersionExists))
		{
			return *It;
		}
	}
	return nullptr;
}

/**
 * The material class Verse generated for a material asset, the class of the wrapper a slot edit puts in the slot, or null. Its name is the
 * asset's package path below its mount with '-' for '/' (two assets of one name in different folders have different classes).
 */
static UClass* FindMaterialClass(const UMaterialInterface& InMaterial)
{
	FString BelowMount = InMaterial.GetPackage()->GetName();
	BelowMount.RightChopInline(BelowMount.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1) + 1);
	const FString Suffix = BelowMount.Replace(TEXT("/"), TEXT("-"));
	for (TObjectIterator<UClass> It; It; ++It)
	{
		if (It->IsChildOf(verse::material::StaticClass()) && !It->HasAnyClassFlags(CLASS_NewerVersionExists) && (It->GetName() == Suffix || It->GetName().EndsWith(FString(TEXT("-")) + Suffix)))
		{
			return *It;
		}
	}
	return nullptr;
}

/** The slot field of a mesh_component class for a slot, by slot name, or null. */
static const FObjectProperty* FindSlotField(const UClass& InClass, FName InSlotName)
{
	for (TFieldIterator<FObjectProperty> It(&InClass); It; ++It)
	{
		if (UE::SceneGraph::MeshMaterialSlots::IsSlotField(**It) && ::Verse::Names::UEPropToVerseFName(It->GetFName()) == InSlotName)
		{
			return *It;
		}
	}
	return nullptr;
}

/** The slot names of a mesh_component class's slot fields. */
static FString DescribeSlotFields(const UClass& InClass)
{
	TArray<FString> Names;
	for (TFieldIterator<FObjectProperty> It(&InClass); It; ++It)
	{
		if (UE::SceneGraph::MeshMaterialSlots::IsSlotField(**It))
		{
			Names.Add(::Verse::Names::UEPropToVerseFName(It->GetFName()).ToString());
		}
	}
	return FString::Join(Names, TEXT(", "));
}

static verse::mesh_component* FindMesh(const verse::entity& InEntity)
{
	for (TNonNullPtr<verse::component> Candidate : InEntity.GetComponents())
	{
		if (verse::mesh_component* Mesh = Cast<verse::mesh_component>(static_cast<verse::component*>(Candidate)))
		{
			return Mesh;
		}
	}
	return nullptr;
}

/** The material asset a slot's wrapper names, as the component holds it; empty when the field or its wrapper is missing. */
static FString ReadSlotMaterial(const verse::mesh_component& InMesh, FName InSlotName, FString& OutDescription)
{
	const FObjectProperty* Field = FindSlotField(*InMesh.GetClass(), InSlotName);
	verse::material* Wrapper = Field != nullptr ? Cast<verse::material>(Field->GetObjectPropertyValue_InContainer(&InMesh)) : nullptr;
	const FString Material = Wrapper != nullptr ? UE::EntityMetaData::Tests::Utils::GetWrapperAssetPath(*Wrapper).ToString() : FString();
	OutDescription = FString::Printf(TEXT("slot '%s': field %s, wrapper '%s' (%s) names '%s'"), *InSlotName.ToString(), Field != nullptr ? TEXT("found") : TEXT("missing"), *GetPathNameSafe(Wrapper), *GetNameSafe(Wrapper != nullptr ? Wrapper->GetClass() : nullptr), *Material);
	return Material;
}

/** The probe entity of the loaded map, found by world, which is the map's whether the entity is saved in the map's package or its own. */
static verse::entity* FindProbeEntity(const UWorld& InWorld)
{
	for (TObjectIterator<verse::entity> It; It; ++It)
	{
		if (It->GetTypedOuter<UWorld>() == &InWorld && !It->IsTemplate() && It->GetName().StartsWith(ProbeEntityName))
		{
			return *It;
		}
	}
	return nullptr;
}

/** Every line logged at Warning or worse, and every line naming a probe slot, while the capture lives. */
class FCapturedLog : public FOutputDevice
{
public:
	FCapturedLog()
	{
		GLog->AddOutputDevice(this);
	}

	virtual ~FCapturedLog() override
	{
		GLog->RemoveOutputDevice(this);
	}

	virtual void Serialize(const TCHAR* InMessage, ELogVerbosity::Type InVerbosity, const FName& InCategory) override
	{
		const ELogVerbosity::Type Level = ELogVerbosity::Type(InVerbosity & ELogVerbosity::VerbosityMask);
		if (Level != ELogVerbosity::NoLogging && (Level <= ELogVerbosity::Warning || FCString::Stristr(InMessage, SlotNamePrefix) != nullptr))
		{
			FScopeLock Lock(&Mutex);
			Lines.Add(FString::Printf(TEXT("%s %s: %s"), *InCategory.ToString(), ToString(Level), InMessage));
		}
	}

	TArray<FString> TakeLines()
	{
		FScopeLock Lock(&Mutex);
		return MoveTemp(Lines);
	}

private:
	FCriticalSection Mutex;
	TArray<FString> Lines;
};

} // namespace UE::EntityMetaData::Tests::SlotRenameProbe

/**
 * Probe: what does loading do with an override saved on a material slot that the mesh asset has since renamed? Each slot
 * is a field of the mesh_component class Verse generates for the asset, named after the slot, and that class is generated
 * again only by the next Verse build or editor start (KEB_MeshAssetChangeNeedsClassRegeneration), so the probe runs its steps Author,
 * Place and Check in one session in VersePrototypes, each started as a new editor process would: the session reset between two steps
 * (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep) and a Verse build where a new process would generate the probe mesh's class.
 *
 * Author copies the tests' truck mesh to a probe asset under /VerseContent/EntityMetaDataSlotRenameProbe and names its slots ProbeSlot0..,
 * so each gets a field on the next Verse build. Place puts an entity with
 * the generated mesh class on the truck map (generated in the test's own content folder, PrepareTruckMap), replaces the material of two
 * slots (A, B), saves the map, then renames slot A on the mesh asset and saves only the mesh. Check (after the reset and a Verse build)
 * loads the map, and reports what slot A (under its new name) and slot B hold, what was logged while loading, and what the metadata says
 * about the entity. Place hands its choices to Check in memory (FProbeState). The probe mesh (ProbeMeshPackage) is deleted at the start
 * and at the end.
 * Check is the canary for the slot case of KEB_RenamedOrRetypedPropertyConvertedOnLoad in EntityMetaDataKnownEngineBehaviors.h.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataSlotRenameProbeTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Probe.SlotRename", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataSlotRenameProbeTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	using namespace UE::EntityMetaData::Tests::SlotRenameProbe;
	using namespace UE::EntityMetaData;
	// Author looks for the probe mesh first (LoadProbeMesh), and LoadObject logs that it failed to find it when the probe mesh is neither in
	// memory nor on disk, which is the case unless an earlier run left it in memory after its file was deleted: once or not at all
	AddExpectedMessagePlain(TEXT("Failed to find object 'StaticMesh /VerseContent/EntityMetaDataSlotRenameProbe/"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	// The asset registry reports the probe mesh's file, which the test's saves wrote, as modified on disk after its package was marked deleted
	// in the editor (DeleteVerseReflectedTestAsset deletes the probe mesh, FAssetRegistryModule::AssetDeleted); the directory watcher decides
	// when it sees the file, so any number
	AddExpectedMessagePlain(TEXT("package was marked as deleted in editor, but has been modified on disk"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ false, /*bVerseMaterialsWithoutRendering*/ false);
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("SlotRename"));
	UE::EntityMetaData::Tests::Content::FTruckMapContent Truck;
	if (!UE::EntityMetaData::Tests::Content::PrepareTruckMap(*this, TestContent.GetPackagePath(), Truck))
	{
		return true;
	}
	const FString SecondOverrideMaterial = GetPathNameSafe(UE::EntityMetaData::Tests::Content::GetTestMaterial(*this).Material);
	// The probe mesh an earlier run left (an editor that crashed or was ended), then this run's, once the last step's reset is done
	if (!UE::EntityMetaData::Tests::Utils::DeleteVerseReflectedTestAsset(*this, ProbeMeshPackage))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		UE::EntityMetaData::Tests::Utils::DeleteVerseReflectedTestAsset(*this, ProbeMeshPackage);
	};
	// What Place hands to Check
	TOptional<FProbeState> HandedState;

	const auto RunStep = [&](const FString& Step) -> bool
	{
		if (Step == TEXT("Author"))
		{
			UStaticMesh* Source = LoadObject<UStaticMesh>(nullptr, SourceMesh);
			UTEST_NOT_NULL("The source mesh loads", Source);

			// Deleted at the start of the test; found when the probe mesh is in memory still
			UStaticMesh* Copy = LoadProbeMesh();
			if (Copy == nullptr)
			{
				UPackage* Package = CreatePackage(ProbeMeshPackage);
				Copy = DuplicateObject<UStaticMesh>(Source, Package, FName(ProbeMeshName));
				UTEST_NOT_NULL("The mesh was copied", Copy);
				Copy->SetFlags(RF_Public | RF_Standalone);
				FAssetRegistryModule::AssetCreated(Copy);
			}
			Copy->Modify();
			TArray<FStaticMaterial>& Slots = Copy->GetStaticMaterials();
			Slots = Source->GetStaticMaterials();
			UTEST_TRUE("The probe mesh has at least two slots", Slots.Num() >= 2);
			for (int32 SlotIndex = 0; SlotIndex < Slots.Num(); ++SlotIndex)
			{
				Slots[SlotIndex].MaterialSlotName = FName(*FString::Printf(TEXT("%s%d"), SlotNamePrefix, SlotIndex));
			}
			Copy->PostEditChange();
			UTEST_TRUE("The probe mesh was saved", SavePackageToDisk(*Copy->GetPackage()));
			AddInfo(FString::Printf(TEXT("[Author] probe mesh with %d slots named %s0..%d."), Slots.Num(), SlotNamePrefix, Slots.Num() - 1));
			return true;
		}

		if (Step == TEXT("Place"))
		{
			UClass* Generated = FindGeneratedClass();
			UTEST_NOT_NULL("Verse generated a mesh class for the probe mesh on this start", Generated);
			UStaticMesh* MeshAsset = LoadProbeMesh();
			UTEST_NOT_NULL("The probe mesh loads", MeshAsset);
			AddInfo(FString::Printf(TEXT("[Place] generated class '%s', slot fields: %s"), *Generated->GetPathName(), *DescribeSlotFields(*Generated)));

			// Placed on the truck map of the test's folder
			FEditorFileUtils::LoadMap(Truck.MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
			UWorld* World = GEditor->GetEditorWorldContext().World();
			UTEST_NOT_NULL("The truck map loaded", World);
			verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			verse::entity* Entity = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(ProbeEntityName));
			UTEST_NOT_NULL("The probe entity was created", Entity);
			UE::SceneGraphAPI::GetOrCreateComponentByType<verse::transform_component>(Entity);
			verse::mesh_component* Mesh = Cast<verse::mesh_component>(UE::SceneGraphAPI::CreateComponent(Entity, Generated));
			UTEST_NOT_NULL("The probe mesh component was created", Mesh);

			// Slots A and B, the first two: each replaced with another material, the way a slot edit does it: a new wrapper of the
			// class Verse generated for that material, set on the slot field.
			FProbeState State;
			const TArray<FStaticMaterial>& Slots = MeshAsset->GetStaticMaterials();
			for (int32 SlotIndex = 0; SlotIndex < 2; ++SlotIndex)
			{
				const FName SlotName = Slots[SlotIndex].MaterialSlotName;
				const FObjectProperty* Field = FindSlotField(*Generated, SlotName);
				UTEST_NOT_NULL(*FString::Printf(TEXT("Slot '%s' has a field"), *SlotName.ToString()), Field);
				const FString Own = GetPathNameSafe(Slots[SlotIndex].MaterialInterface);
				const FString Choice = Own != FirstOverrideMaterial ? FString(FirstOverrideMaterial) : SecondOverrideMaterial;
				UMaterialInterface* Replacement = LoadObject<UMaterialInterface>(nullptr, *Choice);
				UTEST_NOT_NULL(*FString::Printf(TEXT("A replacement material for slot '%s' loads"), *SlotName.ToString()), Replacement);
				UClass* MaterialClass = FindMaterialClass(*Replacement);
				UTEST_NOT_NULL(*FString::Printf(TEXT("Verse generated a material class for '%s'"), *Replacement->GetName()), MaterialClass);
				verse::material* Wrapper = NewObject<verse::material>(Mesh, MaterialClass, NAME_None, RF_Transactional | RF_Public);
				UE::EntityMetaData::Tests::Utils::EditLikeDetailsPanel(*Field, [Field, Mesh, Wrapper]() { Field->SetObjectPropertyValue_InContainer(Mesh, Wrapper); }, *Mesh);
				(SlotIndex == 0 ? State.SlotA : State.SlotB) = SlotName;
				(SlotIndex == 0 ? State.OverrideA : State.OverrideB) = Replacement->GetPathName();
				AddInfo(FString::Printf(TEXT("[Place] slot %d '%s': asset material '%s', replaced with '%s'"), SlotIndex, *SlotName.ToString(), *Own, *Replacement->GetPathName()));
			}
			FString DescriptionA, DescriptionB;
			ReadSlotMaterial(*Mesh, State.SlotA, DescriptionA);
			ReadSlotMaterial(*Mesh, State.SlotB, DescriptionB);
			AddInfo(FString::Printf(TEXT("[Place, overridden] %s | %s"), *DescriptionA, *DescriptionB));

			TArray<UPackage*> Packages = { World->GetPackage() };
			Packages.AddUnique(Entity->GetPackage());
			UTEST_TRUE("The truck map was saved with the probe entity", UEditorLoadingAndSavingUtils::SavePackages(Packages, /*bOnlyDirty*/ false));
			HandedState = State;
			AddInfo(FString::Printf(TEXT("[Place, saved] probe entity '%s' in package '%s'"), *Entity->GetPathName(), *Entity->GetPackage()->GetName()));

			// The rename, on the asset only; the map is not saved again.
			const int32 SlotIndexA = MeshAsset->GetMaterialIndex(State.SlotA);
			UTEST_TRUE("Slot A is on the probe mesh", SlotIndexA != INDEX_NONE);
			const FName RenamedA(*(State.SlotA.ToString() + RenamedSuffix));
			MeshAsset->Modify();
			MeshAsset->GetStaticMaterials()[SlotIndexA].MaterialSlotName = RenamedA;
			MeshAsset->PostEditChange();
			UTEST_TRUE("The probe mesh was saved with slot A renamed", SavePackageToDisk(*MeshAsset->GetPackage()));
			AddInfo(FString::Printf(TEXT("[Place] slot '%s' renamed to '%s' on the asset; generated class in this session '%s', slot fields: %s"), *State.SlotA.ToString(), *RenamedA.ToString(), *GetPathNameSafe(FindGeneratedClass()), FindGeneratedClass() != nullptr ? *DescribeSlotFields(*FindGeneratedClass()) : TEXT("-")));

			UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			return true;
		}

		if (Step == TEXT("Check"))
		{
			UTEST_TRUE("Place handed its probe state", HandedState.IsSet());
			const FProbeState State = HandedState.GetValue();
			const FName RenamedA(*(State.SlotA.ToString() + RenamedSuffix));

			UClass* Generated = FindGeneratedClass();
			UTEST_NOT_NULL("Verse generated a mesh class for the probe mesh on this start", Generated);
			AddInfo(FString::Printf(TEXT("[Check] generated class '%s', slot fields: %s"), *Generated->GetPathName(), *DescribeSlotFields(*Generated)));
			UTEST_TRUE("The generated class has a field for the renamed slot and none for the old name", FindSlotField(*Generated, RenamedA) != nullptr && FindSlotField(*Generated, State.SlotA) == nullptr);

			TArray<FString> LoadLog;
			{
				FCapturedLog Captured;
				FEditorFileUtils::LoadMap(Truck.MapFilename, /*LoadAsTemplate*/ false, /*bShowProgress*/ false);
				LoadLog = Captured.TakeLines();
			}
			AddInfo(FString::Printf(TEXT("[Check] logged while loading the map (warnings and worse, and lines naming a probe slot): %d line(s)%s%s"), LoadLog.Num(), LoadLog.IsEmpty() ? TEXT("") : TEXT(": "), *FString::Join(LoadLog, TEXT(" || "))));

			UWorld* World = GEditor->GetEditorWorldContext().World();
			verse::entity* Entity = World != nullptr ? FindProbeEntity(*World) : nullptr;
			if (Entity == nullptr)
			{
				for (TObjectIterator<verse::entity> It; It; ++It)
				{
					if (!It->IsTemplate())
					{
						AddInfo(FString::Printf(TEXT("[Check] entity in memory: '%s' (world '%s', package '%s')"), *It->GetPathName(), *GetPathNameSafe(It->GetTypedOuter<UWorld>()), *It->GetPackage()->GetName()));
					}
				}
			}
			UTEST_NOT_NULL("The probe entity loaded", Entity);
			verse::mesh_component* Mesh = FindMesh(*Entity);
			UTEST_NOT_NULL("The probe entity loaded with its mesh", Mesh);

			UStaticMesh* MeshAsset = LoadProbeMesh();
			UTEST_NOT_NULL("The probe mesh loads", MeshAsset);
			const int32 SlotIndexA = MeshAsset->GetMaterialIndex(RenamedA);
			const FString AssetMaterialA = SlotIndexA != INDEX_NONE ? GetPathNameSafe(MeshAsset->GetMaterial(SlotIndexA)) : FString();

			// The class default wrapper of the renamed slot, for what "no override" holds on this start.
			FString DefaultDescriptionA;
			const FString DefaultMaterialA = ReadSlotMaterial(*CastChecked<verse::mesh_component>(Mesh->GetClass()->GetDefaultObject()), RenamedA, DefaultDescriptionA);

			FString DescriptionA, DescriptionB;
			const FString MaterialA = ReadSlotMaterial(*Mesh, RenamedA, DescriptionA);
			const FString MaterialB = ReadSlotMaterial(*Mesh, State.SlotB, DescriptionB);
			AddInfo(FString::Printf(TEXT("[Check, fresh start] renamed %s | control %s | class default of the renamed %s | asset material of the renamed slot '%s' (saved overrides '%s', '%s')"), *DescriptionA, *DescriptionB, *DefaultDescriptionA, *AssetMaterialA, *State.OverrideA, *State.OverrideB));

			// A subobject the component saved for the old field, if loading still created it: nothing refers to it.
			const UObject* OldWrapper = nullptr;
			ForEachObjectWithOuter(Mesh, [&OldWrapper, &State](UObject* Inner)
			{
				if (Inner->IsA<verse::material>() && ::Verse::Names::UEPropToVerseFName(Inner->GetFName()) == State.SlotA)
				{
					OldWrapper = Inner;
				}
			}, EGetObjectsFlags::None);
			AddInfo(FString::Printf(TEXT("[Check] wrapper subobject named after the old slot field: %s"), OldWrapper != nullptr ? *OldWrapper->GetPathName() : TEXT("none in memory")));

			TArray<TObjectPtr<UMaterialInterface>> Live;
			Mesh->GetUEMaterials(Live);
			TArray<FString> LiveNames;
			for (const TObjectPtr<UMaterialInterface>& Material : Live)
			{
				LiveNames.Add(GetNameSafe(Material));
			}
			AddInfo(FString::Printf(TEXT("[Check] live material cache by slot index: %s"), *FString::Join(LiveNames, TEXT(", "))));

			// What the metadata says about the entity today, and whether it matches the load: the record is usable (the value of the
			// old slot is dropped when it is read, as loading drops it), and each of the two slots draws from metadata what the
			// loaded component draws.
			UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
			UTEST_NOT_NULL("[Check] the truck map has entity metadata", WorldMetaData);
			{
				WorldMetaData->Refresh();
				const UE::EntityMetaData::FEntityMetaDataStore& Store = WorldMetaData->GetStore();
				const UE::EntityMetaData::FEntityMetaDataId StoreEntityId = Store.FindEntity(FSoftObjectPath(Entity));
				const bool bStale = StoreEntityId.IsSet() && EnumHasAnyFlags(Store.GetEntityIssues(StoreEntityId), UE::EntityMetaData::EIssue::StaleRecord);
				AddInfo(FString::Printf(TEXT("[Check] metadata: entity %s, issues '%s', usable %d"), StoreEntityId.IsSet() ? TEXT("found") : TEXT("not found"), StoreEntityId.IsSet() ? *LexToString(Store.GetEntityIssues(StoreEntityId)) : TEXT("-"), StoreEntityId.IsSet() && Store.IsEntityUsable(StoreEntityId)));

				UTEST_TRUE("[Check] the probe entity is in the metadata", StoreEntityId.IsSet());
				TestFalse(TEXT("[Check] the renamed slot does not make the record stale"), bStale);
				TestTrue(TEXT("[Check] the probe entity is usable from metadata"), Store.IsEntityUsable(StoreEntityId));

				const FEntityMetaDataComposedRecord* Composed = Store.FindComposedRecord(StoreEntityId);
				UTEST_NOT_NULL("[Check] the probe entity has a composed record", Composed);
				TArray<TObjectPtr<UMaterialInterface>> MetaDataMaterials;
				UE::EntityMetaData::Tests::Utils::BuildRecordMaterials(*Composed, *MeshAsset, nullptr, MetaDataMaterials);
				auto DrawnFromMetaData = [&MetaDataMaterials, MeshAsset](int32 SlotIndex) -> const UMaterialInterface*
				{
					const UMaterialInterface* Drawn = MetaDataMaterials.IsValidIndex(SlotIndex) && MetaDataMaterials[SlotIndex] != nullptr ? MetaDataMaterials[SlotIndex].Get() : MeshAsset->GetMaterial(SlotIndex);
					// A slot whose wrapper has parameters draws a material instance over the wrapper's material, as the runtime does
					const UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Drawn);
					return MID != nullptr ? MID->Parent.Get() : Drawn;
				};
				const int32 SlotIndexB = MeshAsset->GetMaterialIndex(State.SlotB);
				// Against the material each slot's wrapper names once loaded (a runtime material instance over it is what draws).
				UTEST_TRUE("[Check] both probe slots are on the mesh", SlotIndexA != INDEX_NONE && SlotIndexB != INDEX_NONE);
				TestEqual(TEXT("[Check] the renamed slot draws from metadata what it draws once loaded (the mesh's own material)"), GetPathNameSafe(DrawnFromMetaData(SlotIndexA)), MaterialA);
				TestEqual(TEXT("[Check] the slot that was not renamed draws from metadata what it draws once loaded (its replacement)"), GetPathNameSafe(DrawnFromMetaData(SlotIndexB)), MaterialB);
			}

			// Canary: the replacement saved on the old slot is dropped and the renamed slot holds what its class default holds; the
			// other slot keeps its replacement.
			TestTrue(TEXT("Known engine behavior KEB_RenamedOrRetypedPropertyConvertedOnLoad changed: see EntityMetaDataKnownEngineBehaviors.h (the renamed slot keeps the replacement saved under its old name)"), MaterialA != State.OverrideA && MaterialA == DefaultMaterialA);
			TestEqual(TEXT("The slot that was not renamed keeps its replacement after loading"), MaterialB, State.OverrideB);
			return true;
		}

		AddError(FString::Printf(TEXT("Unknown step '%s': use Author, Place or Check."), *Step));
		return false;
	};

	// Each step starts as a new editor process would (ResetSessionForNextStep: the test's content and its external packages unloaded), with the
	// class Verse generates at startup for the probe mesh as saved by the step before (a Verse build in the session)
	const FString MeshFile = FPackageName::LongPackageNameToFilename(ProbeMeshPackage, FPackageName::GetAssetPackageExtension());
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { TestContent.GetPackagePath() },
	};
	bool bPassed = RunStep(TEXT("Author"));
	bPassed = bPassed && UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, MeshFile);
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, TEXT("SlotRename after Author"));
	bPassed = bPassed && RunStep(TEXT("Place"));
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, TEXT("SlotRename after Place"));
	bPassed = bPassed && UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, MeshFile);
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, TEXT("SlotRename after the Verse build for Check"));
	bPassed = bPassed && RunStep(TEXT("Check"));
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, TEXT("SlotRename after Check"));
	return bPassed;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
