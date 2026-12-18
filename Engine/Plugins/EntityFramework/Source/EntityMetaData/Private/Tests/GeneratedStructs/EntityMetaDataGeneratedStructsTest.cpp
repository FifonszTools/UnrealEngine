// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "Entity.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "MetaData/Rules/EntityMetaDataPayloadMapping.h"
#include "Hash/CityHash.h"
#include "Tests/EntityMetaDataGeneratedTestTypes.h"
#include "Tests/EntityMetaDataGeneratedTestUtils.h"
#include "Tests/EntityMetaDataTestContent.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "Interfaces/IPluginManager.h"
#include "MeshEntityComponent.h"
#include "MetaData/MeshMaterialSlots.h"
#include "MetaData/Compose/EntityMetaDataComposeEntityRecordLevel.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Record/EntityMetaDataComponentLevelCodec.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Record/EntityMetaDataRecordPath.h"
#include "MetaData/Tests/EntityMetaDataSimulatedSave.h"
#include "MetaData/Write/EntityMetaDataCaptureComponentLevel.h"
#include "Read/EntityMetaDataInheritanceLevelsReport.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/OverriddenPropertySet.h"
#include "TransformEntityComponent.h"
#include "UObject/CoreRedirects.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseClass.h"

/*
 * Unit tests of the entity metadata type generator (EntityMetaDataGeneratedStructs.h): the types generated for the mesh and
 * transform components, their names, the cache and its invalidation. The mesh cases use the tests' truck mesh class (SM_TestTruck) and
 * second material M_TestSecond, in the VerseContent plugin (FindTruckMeshTestTypes): not checked where that plugin is not enabled or holds
 * no test content, a failure where it does and the classes are not found.
 */
namespace UE::EntityMetaData::Tests::GeneratedStructs
{

using namespace UE::EntityMetaData::Generated;

static const FProperty* FindByVerseName(const UStruct* InStruct, FName InName)
{
	for (TFieldIterator<FProperty> It(InStruct); It; ++It)
	{
		if (::Verse::Names::UEPropToVerseFName(It->GetFName()) == InName)
		{
			return *It;
		}
	}
	return nullptr;
}

static const TCHAR* const TruckMeshClassPath = Content::Assets::TruckMeshClassPath;
static const TCHAR* const SecondMaterialClassPath = Content::Assets::SecondMaterialClassPath;

static FString DescribeType(const FProperty& InProperty)
{
	FString Type = InProperty.GetClass()->GetName();
	if (const FStructProperty* StructProperty = CastField<FStructProperty>(&InProperty))
	{
		Type += FString::Printf(TEXT("(%s, native %d, immutable %d)"), *StructProperty->Struct->GetPathName(), StructProperty->Struct->UseNativeSerialization(), (StructProperty->Struct->StructFlags & STRUCT_Immutable) != 0);
	}
	else if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(&InProperty))
	{
		Type += FString::Printf(TEXT("(%s)"), *GetNameSafe(ObjectProperty->PropertyClass));
	}
	else if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(&InProperty))
	{
		Type += FString::Printf(TEXT("(%s, underlying %s)"), *GetNameSafe(EnumProperty->GetEnum()), *EnumProperty->GetUnderlyingProperty()->GetClass()->GetName());
	}
	else if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(&InProperty))
	{
		Type += FString::Printf(TEXT("(%s)"), *OptionalProperty->GetValueProperty()->GetClass()->GetName());
	}
	return Type;
}

/** Every property declared by InClass itself (not its supers), with its reflected type, size and the flags that matter for a free struct. */
static void DumpDeclaredProperties(const UStruct* InClass, const UObject* InInstance)
{
	const UVerseClass* VerseClass = Cast<UVerseClass>(InClass);
	UE_LOGF(LogTemp, Display, "[GeneratedStructs] class %ls (verse %d, native bound %d)", *InClass->GetPathName(), VerseClass != nullptr, VerseClass != nullptr ? VerseClass->IsNativeBound() : -1);
	for (TFieldIterator<FProperty> It(InClass, EFieldIteratorFlags::ExcludeSuper); It; ++It)
	{
		FString Value;
		if (InInstance != nullptr)
		{
			It->ExportTextItem_InContainer(Value, InInstance, nullptr, nullptr, PPF_None);
		}
		UE_LOGF(LogTemp, Display, "[GeneratedStructs]   %ls : %ls, size %d, flags 0x%llx, instanced %d, net %d = %ls", *It->GetName(), *DescribeType(**It), It->GetSize(), (uint64)It->GetPropertyFlags(), It->HasAnyPropertyFlags(CPF_PersistentInstance | CPF_InstancedReference), It->HasAnyPropertyFlags(CPF_Net), *Value.Left(160));
		if (const FStructProperty* StructProperty = CastField<FStructProperty>(*It))
		{
			for (TFieldIterator<FProperty> MemberIt(StructProperty->Struct); MemberIt; ++MemberIt)
			{
				UE_LOGF(LogTemp, Display, "[GeneratedStructs]       member %ls : %ls", *MemberIt->GetName(), *DescribeType(**MemberIt));
			}
		}
	}
}

/**
 * Paths of the object properties a type holds, at any depth (generated nested types included). A soft object reference is not one: its path
 * is held in the record's asset paths, never an object.
 */
static void FindObjectProperties(const UStruct& InType, const FString& InPrefix, TArray<FString>& Out)
{
	for (TFieldIterator<FProperty> It(&InType); It; ++It)
	{
		const FString Path = InPrefix + It->GetName();
		if ((CastField<FObjectPropertyBase>(*It) != nullptr && CastField<FSoftObjectProperty>(*It) == nullptr) || CastField<FInterfaceProperty>(*It) != nullptr)
		{
			Out.Add(Path);
		}
		else if (const FStructProperty* StructProperty = CastField<FStructProperty>(*It))
		{
			FindObjectProperties(*StructProperty->Struct, Path + TEXT("."), Out);
		}
		else if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(*It))
		{
			if (CastField<FObjectPropertyBase>(ArrayProperty->Inner) != nullptr)
			{
				Out.Add(Path + TEXT("[]"));
			}
		}
	}
}

/**
 * The truck mesh component class and the material class of M_TestSecond (VerseContent), whose wrapper has a color and a scalar parameter.
 * False when the plugin is not enabled or holds no test content (an info says what is not checked) or a class is missing (an error).
 */
static bool FindTruckMeshTestTypes(FAutomationTestBase& InTest, const TCHAR* InNotChecked, UClass*& OutMeshClass, UClass*& OutMaterialClass)
{
	OutMeshClass = nullptr;
	OutMaterialClass = nullptr;
	if (!Utils::IsTestPluginEnabled(InTest, Utils::TestContentPlugin, InNotChecked))
	{
		return false;
	}
	OutMeshClass = LoadObject<UClass>(nullptr, TruckMeshClassPath);
	OutMaterialClass = LoadObject<UClass>(nullptr, SecondMaterialClassPath);
	return InTest.TestNotNull(TEXT("The truck mesh component class (VerseContent)"), OutMeshClass) && InTest.TestNotNull(TEXT("The material class of M_TestSecond (VerseContent)"), OutMaterialClass);
}

/**
 * A truck mesh component (in the transient package) whose material slot Tan, one of the truck mesh's slots, holds a new wrapper of InMaterialClass.
 */
static verse::mesh_component* MakeMeshWithTanOf(UClass& InMeshClass, UClass& InMaterialClass)
{
	verse::mesh_component* Mesh = NewObject<verse::mesh_component>(GetTransientPackage(), &InMeshClass, NAME_None, RF_Transactional);
	const FObjectProperty* TanSlot = CastField<FObjectProperty>(FindByVerseName(&InMeshClass, "Tan"));
	if (Mesh == nullptr || TanSlot == nullptr)
	{
		return nullptr;
	}
	TanSlot->SetObjectPropertyValue_InContainer(Mesh, NewObject<UObject>(Mesh, &InMaterialClass, NAME_None, RF_Transactional));
	return Mesh;
}

/** The header a component's class default object has: its subobjects at every depth (GetDefaultsLevel). */
static FEntityMetaDataComponentHeader GetDefaultHeader(const UClass& InClass)
{
	const FMetaDataUseScope UseScope;
	const Record::FComponentLevel* Defaults = Record::GetDefaultsLevel(InClass);
	const FEntityMetaDataComponentHeader* Header = Defaults != nullptr ? Defaults->Header.GetPtrOrNull() : nullptr;
	return Header != nullptr ? *Header : FEntityMetaDataComponentHeader();
}

/** The header InComponent has at its level (CaptureComponentLevel). */
static FEntityMetaDataComponentHeader GetHeaderOf(const verse::component& InComponent)
{
	UE::EntityMetaData::Tests::Hooks::FSimulatedSave Save(&InComponent);
	Record::FComponentLevel Level;
	const FEntityMetaDataComponentHeader* Header = Write::CaptureComponentLevel(Save.GetContext(), InComponent, Level) ? Level.Header.GetPtrOrNull() : nullptr;
	return Header != nullptr ? *Header : FEntityMetaDataComponentHeader();
}

/** The record path of one segment, the field InField itself. */
static FEntityMetaDataRecordPath FieldPath(FName InField)
{
	return FEntityMetaDataRecordPath(InField);
}

/** The record path InText ("Details[D0].Layers[L0]") names. */
static FEntityMetaDataRecordPath TextPath(const TCHAR* InText)
{
	return FEntityMetaDataRecordPath::Parse(InText);
}

/** The key a payload struct's name hashes: the component class twice (rules owner, class), then each subobject property path and class, by path. */
static FString MakePayloadKey(const UClass& InComponentClass, const FEntityMetaDataComponentHeader& InHeader)
{
	FString Key = InComponentClass.GetPathName() + TEXT("|") + InComponentClass.GetPathName();
	TArray<FEntityMetaDataRecordPath> Paths;
	InHeader.SubObjects.GetKeys(Paths);
	Paths.Sort(&FEntityMetaDataRecordPath::LessByText);
	for (const FEntityMetaDataRecordPath& Path : Paths)
	{
		Key += FString::Printf(TEXT("|%s=%s"), *Path.ToString(), *UE::EntityMetaData::Tests::GeneratedUtils::GetSubObjectClassPath(InHeader, Path).ToString());
	}
	return Key;
}

/** Whether InProperty is an editable property declared by one of the UEntityMetaDataTest classes (EntityMetaDataGeneratedTestTypes.h). */
static bool IsTestClassProperty(const FProperty& InProperty)
{
	const UClass* Owner = InProperty.GetOwnerClass();
	return InProperty.HasAnyPropertyFlags(CPF_Edit) && Owner != nullptr && Owner->GetName().StartsWith(TEXT("EntityMetaDataTest"));
}

/** The class the test record rules apply to (null: none), and the properties they record. */
struct FTestRulesState
{
	TWeakObjectPtr<const UClass> Class;
	TFunction<bool(const FProperty&)> ShouldRecord;
};

static FTestRulesState& GetTestRules()
{
	static FTestRulesState State;
	return State;
}

/**
 * Applies test record rules to Class for its scope, at every depth: the properties ShouldRecord accepts, every editable property a
 * UEntityMetaDataTest class declares by default. Registered for the scope only (Registration); outside a scope no test rules exist, so no
 * validation sees them. The metadata is told when the scope starts and when the scope ends (Tests::Hooks::NotifyComponentRecordRulesChanged).
 */
struct FScopedTestRules
{
	explicit FScopedTestRules(const UClass& InClass, TFunction<bool(const FProperty&)> InShouldRecord = nullptr)
		: Registration([]() -> const UClass* { return GetTestRules().Class.Get(); }, [](const UObject&)
		{
			UE::EntityMetaData::Rules::FComponentRecordRules RecordRules;
			RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return GetTestRules().ShouldRecord && GetTestRules().ShouldRecord(Property); };
			return RecordRules;
		})
	{
		GetTestRules().Class = &InClass;
		GetTestRules().ShouldRecord = InShouldRecord ? MoveTemp(InShouldRecord) : TFunction<bool(const FProperty&)>([](const FProperty& Property) { return IsTestClassProperty(Property); });
		UE::EntityMetaData::Tests::Hooks::NotifyComponentRecordRulesChanged();
	}

	~FScopedTestRules()
	{
		GetTestRules().Class = nullptr;
		GetTestRules().ShouldRecord = nullptr;
		UE::EntityMetaData::Tests::Hooks::NotifyComponentRecordRulesChanged();
	}

	/** The test rules' registration, removed after the destructor's body has run. */
	UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules Registration;
};

/** The names of the element fields ("<field>[<element>]") a type holds, sorted and joined. */
static FString DescribeElementFields(const UScriptStruct* InType)
{
	TArray<FString> Names;
	for (TFieldIterator<FProperty> It(InType); InType != nullptr && It; ++It)
	{
		if (It->GetName().Contains(TEXT("[")))
		{
			Names.Add(It->GetName());
		}
	}
	Names.Sort();
	return InType != nullptr ? FString::Join(Names, TEXT(", ")) : FString(TEXT("<no type>"));
}

/** Adds a header entry: the subobject of InClass named InName at InPath. */
static void AddHeaderEntry(const TCHAR* InPath, const UClass& InClass, const TCHAR* InName, FEntityMetaDataComponentHeader& InOutHeader)
{
	FEntityMetaDataSavedComponentSubObjectEntry& Entry = InOutHeader.SubObjects.Add(TextPath(InPath));
	InOutHeader.SubObjectClasses.Add(TextPath(InPath), FSoftClassPath(&InClass));
	Entry.SubObjectName = FName(InName);
}

} // namespace UE::EntityMetaData::Tests::GeneratedStructs

namespace UE::EntityMetaData::Rules
{
/** The tests' access to FPayloadMapping::ApplyFieldsToStruct, for destination structs made at run time. */
struct FPayloadMappingTestAccess
{
	static FPayloadMappingApplyResult ApplyFieldsToStruct(const FPayloadMapping& InMapping, const UStruct& InSourceStruct, const void* InSourceMemory, const UScriptStruct& InDestinationType, void* InOutDestination)
	{
		return InMapping.ApplyFieldsToStruct(InSourceStruct, InSourceMemory, InDestinationType, InOutDestination);
	}
};
} // namespace UE::EntityMetaData::Rules

/**
 * Diagnostic, not a check: the reflected fields of the native Verse component classes and of a truck mesh component, logged, to see
 * what the generator works from. The diagnostic asserts nothing and is run by hand, not by any automated run (MeshAndTransform checks
 * the generated structs).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsDumpTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Diagnostics.DumpNativeFields", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsDumpTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	DumpDeclaredProperties(verse::mesh_component::StaticClass(), verse::mesh_component::StaticClass()->GetDefaultObject());
	DumpDeclaredProperties(verse::component::StaticClass(), nullptr);
	DumpDeclaredProperties(verse::transform_component::StaticClass(), verse::transform_component::StaticClass()->GetDefaultObject());
	UClass* TruckMeshClass = nullptr;
	UClass* MaterialClass = nullptr;
	if (const verse::mesh_component* Mesh = FindTruckMeshTestTypes(*this, TEXT("the truck mesh's fields"), TruckMeshClass, MaterialClass) ? MakeMeshWithTanOf(*TruckMeshClass, *MaterialClass) : nullptr)
	{
		DumpDeclaredProperties(Mesh->GetClass(), Mesh);
		for (const FProperty* Property : GetSubObjectFields(*Mesh->GetClass()))
		{
			if (const UObject* Wrapper = CastField<FObjectProperty>(Property) != nullptr ? CastFieldChecked<FObjectProperty>(Property)->GetObjectPropertyValue_InContainer(Mesh) : nullptr)
			{
				DumpDeclaredProperties(Wrapper->GetClass(), Wrapper);
			}
		}
	}
	else
	{
		AddInfo(TEXT("Only the native classes were dumped."));
	}
	return true;
}

/**
 * The types of the transform component and of a truck mesh component: the recorded properties become fields, the
 * material slot an entry of the fixed header (path, class, name) and a nested struct in the payload, object references FName paths; no
 * generated struct holds an object property; the payload's name holds the component class and a hash of the class paths, the nested struct
 * has the fixed name.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsShapeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.MeshAndTransform", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsShapeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	// Transform: the local transform, and nothing else
	const UClass& TransformClass = *verse::transform_component::StaticClass();
	const UScriptStruct* TransformHeader = GetHeaderStruct();
	const FEntityMetaDataComponentHeader EmptyHeader;
	const UScriptStruct* TransformPayload = GetPayloadStruct(TransformClass, EmptyHeader);
	if (!TestNotNull(TEXT("Transform header"), TransformHeader) || !TestNotNull(TEXT("Transform payload"), TransformPayload))
	{
		return false;
	}
	// One fixed header struct: the subobjects and the unrecorded saved values
	TestTrue(TEXT("The header struct is FEntityMetaDataSavedComponentHeader"), TransformHeader == FEntityMetaDataSavedComponentHeader::StaticStruct());
	TestTrue(TEXT("Transform has no subobject"), GetDefaultHeader(TransformClass).SubObjects.IsEmpty());
	const FProperty* Local = FindByVerseName(TransformPayload, verse::transform_component::GetLocalTransformVerseName());
	TestNotNull(TEXT("Transform payload holds the local transform"), Local);
	int32 NumTransformFields = 0;
	for (TFieldIterator<FProperty> It(TransformPayload); It; ++It)
	{
		++NumTransformFields;
	}
	TestEqual(TEXT("Transform payload holds one field"), NumTransformFields, 1);
	TestEqual(TEXT("Transform payload name: the component class, then the hash of the layout"), TransformPayload->GetName(), MakeGeneratedStructName(TEXT("V"), TransformClass.GetName(), MakePayloadKey(TransformClass, EmptyHeader)));
	TestTrue(TEXT("Transform payload name starts with EntityMetaData_V_ and the class name"), TransformPayload->GetName().StartsWith(TEXT("EntityMetaData_V_") + TransformClass.GetName() + TEXT("_")));
	TestTrue(TEXT("Types live in the generated structs package"), TransformPayload->GetPackage() == GetGeneratedStructsPackage() && GetGeneratedStructsPackage()->GetName() == TEXT("/Temp/EntityMetaDataTypes"));
	if (const FStructProperty* LocalStruct = CastField<FStructProperty>(Local))
	{
		AddInfo(FString::Printf(TEXT("Local transform: %s, native serialization %d"), *LocalStruct->Struct->GetPathName(), LocalStruct->Struct->UseNativeSerialization()));
	}
	TArray<FString> ObjectProperties;
	FindObjectProperties(*TransformPayload, TEXT("transform."), ObjectProperties);

	UClass* TruckMeshClass = nullptr;
	UClass* MaterialClass = nullptr;
	if (!FindTruckMeshTestTypes(*this, TEXT("the mesh types"), TruckMeshClass, MaterialClass))
	{
		TestEqual(TEXT("No object property in a generated struct"), FString::Join(ObjectProperties, TEXT(", ")), FString());
		return true;
	}
	// A truck mesh whose Tan slot holds a wrapper with parameters (M_TestSecond: Color, Roughness)
	const verse::mesh_component* Mesh = MakeMeshWithTanOf(*TruckMeshClass, *MaterialClass);
	UTEST_NOT_NULL("A truck mesh with an M_TestSecond wrapper in its Tan slot", Mesh);

	// Mesh: the Tan slot is a subobject field; its entry in the header, its wrapper's generated struct in the payload
	const UClass& MeshClass = *Mesh->GetClass();
	const TArray<const FProperty*> SubObjectFields = GetSubObjectFields(MeshClass);
	const FProperty* TanSlot = FindByVerseName(&MeshClass, "Tan");
	TestTrue(TEXT("The Tan slot is a subobject field"), TanSlot != nullptr && SubObjectFields.Contains(TanSlot));
	const FEntityMetaDataComponentHeader MeshHeader = GetHeaderOf(*Mesh);
	const FEntityMetaDataComponentHeader DefaultMeshHeader = GetDefaultHeader(MeshClass);
	for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : MeshHeader.SubObjects)
	{
		const FEntityMetaDataSavedComponentSubObjectEntry* Default = DefaultMeshHeader.SubObjects.Find(Pair.Key);
		AddInfo(FString::Printf(TEXT("Slot %s: component %s (%s), class default %s"), *Pair.Key.ToString(), *UE::EntityMetaData::Tests::GeneratedUtils::GetSubObjectClassPath(MeshHeader, Pair.Key).ToString(), *Pair.Value.SubObjectName.ToString(), Default != nullptr ? *UE::EntityMetaData::Tests::GeneratedUtils::GetSubObjectClassPath(DefaultMeshHeader, Pair.Key).ToString() : TEXT("none")));
	}
	const UScriptStruct* MeshPayload = GetPayloadStruct(MeshClass, MeshHeader);
	if (!TestNotNull(TEXT("Mesh payload"), MeshPayload) || TanSlot == nullptr)
	{
		return false;
	}
	const FEntityMetaDataSavedComponentSubObjectEntry* TanEntry = MeshHeader.SubObjects.Find(UE::EntityMetaData::Tests::GeneratedStructs::FieldPath(TanSlot->GetFName()));
	const FStructProperty* TanField = CastField<FStructProperty>(MeshPayload->FindPropertyByName(TanSlot->GetFName()));
	const UObject* TanWrapper = CastFieldChecked<FObjectProperty>(TanSlot)->GetObjectPropertyValue_InContainer(Mesh);
	if (TestNotNull(TEXT("Header names the Tan slot's subobject"), TanEntry) && TestNotNull(TEXT("Tan wrapper"), TanWrapper))
	{
		TestEqual(TEXT("Tan entry: the wrapper's class"), UE::EntityMetaData::Tests::GeneratedUtils::GetSubObjectClassPath(MeshHeader, UE::EntityMetaData::Tests::GeneratedStructs::FieldPath(TanSlot->GetFName())).ToString(), TanWrapper->GetClass()->GetPathName());
		TestEqual(TEXT("Tan entry: the wrapper's name"), TanEntry->SubObjectName, TanWrapper->GetFName());
	}
	if (TestNotNull(TEXT("Payload holds Tan as a struct"), TanField) && TestNotNull(TEXT("Tan wrapper"), TanWrapper))
	{
		TestTrue(TEXT("Tan's struct is the wrapper class's generated struct"), TanField->Struct == GetGeneratedStruct(MeshClass, MeshHeader, UE::EntityMetaData::Tests::GeneratedStructs::FieldPath(TanSlot->GetFName())));
		TestNotNull(TEXT("Tan's generated struct holds the scalar parameter Roughness"), FindByVerseName(TanField->Struct, "Roughness"));
		TestNotNull(TEXT("Tan's generated struct holds the color parameter Color"), FindByVerseName(TanField->Struct, "Color"));
		TestNotNull(TEXT("Tan's generated struct holds the asset path as a soft object reference"), CastField<FSoftObjectProperty>(TanField->Struct->FindPropertyByName(GetAssetPathFieldName())));
		TestEqual(TEXT("Generated struct name: the fixed nested struct name"), TanField->Struct->GetFName(), GetNestedStructName());
	}
	TestNotNull(TEXT("Payload holds the visibility"), FindByVerseName(MeshPayload, "VisibleInternal"));
	TestNotNull(TEXT("Payload holds TranslucencySortPriority"), FindByVerseName(MeshPayload, "TranslucencySortPriority"));
	TestEqual(TEXT("Payload name: the component class, then the hash of the layout"), MeshPayload->GetName(), MakeGeneratedStructName(TEXT("V"), MeshClass.GetName(), MakePayloadKey(MeshClass, MeshHeader)));
	FindObjectProperties(*MeshPayload, TEXT("mesh payload."), ObjectProperties);
	TestEqual(TEXT("No object property in a generated struct"), FString::Join(ObjectProperties, TEXT(", ")), FString());

	// Every recorded subobject field of every mesh class is either a material slot or mesh_component::Mesh, and every such recorded field is a subobject field
	int32 NumMeshClasses = 0;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		if (!It->IsChildOf<verse::mesh_component>() || It->HasAnyClassFlags(CLASS_NewerVersionExists) || It->GetName().StartsWith(TEXT("SKEL_")) || It->GetName().StartsWith(TEXT("REINST_")))
		{
			continue;
		}
		++NumMeshClasses;
		for (const FProperty* Property : UE::EntityMetaData::Generated::GetRecordedProperties(**It))
		{
			const bool bExpectedSubObjectField = UE::SceneGraph::MeshMaterialSlots::IsSlotField(*Property)
				|| UE::EntityMetaData::Rules::GetVerseNameOfRecordKey(Property->GetFName()) == GET_MEMBER_NAME_CHECKED(verse::mesh_component, Mesh);
			TestEqual(*FString::Printf(TEXT("%s.%s: subobject field iff material slot or Mesh"), *It->GetName(), *Property->GetName()), IsSubObjectField(**It, *Property), bExpectedSubObjectField);
		}
	}
	AddInfo(FString::Printf(TEXT("Subobject field detection checked on %d mesh classes."), NumMeshClasses));
	return true;
}

/** A type keeps its name when it is generated again from the same class, and the previous type is renamed away and kept. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsNamesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.StableNames", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsNamesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	TestEqual(TEXT("Type names ignore the key's case"), MakeGeneratedStructName(TEXT("V"), TEXT("/Game/A.B")), MakeGeneratedStructName(TEXT("V"), TEXT("/game/a.b")));
	TestNotEqual(TEXT("Type names differ per kind"), MakeGeneratedStructName(TEXT("V"), TEXT("/Game/A.B")), MakeGeneratedStructName(TEXT("H"), TEXT("/Game/A.B")));

	const UClass& TransformClass = *verse::transform_component::StaticClass();
	const FEntityMetaDataComponentHeader EmptyHeader;
	const UScriptStruct* First = GetPayloadStruct(TransformClass, EmptyHeader);
	const FString Name = First->GetName();
	TWeakObjectPtr<const UScriptStruct> WeakFirst = First;
	InvalidateGeneratedStructs();
	const UScriptStruct* Second = GetPayloadStruct(TransformClass, EmptyHeader);
	TestEqual(TEXT("The name is the same in the next generation"), Second->GetName(), Name);
	TestTrue(TEXT("The next generation is a new type"), Second != First);
	TestTrue(TEXT("The previous type is kept"), WeakFirst.IsValid());
	TestTrue(TEXT("The previous type is renamed to <name>_Old_<n>"), WeakFirst.IsValid() && WeakFirst->GetName().StartsWith(Name + TEXT("_Old_")));
	TestTrue(TEXT("The name finds the new type"), FindObject<UScriptStruct>(GetGeneratedStructsPackage(), *Name) == Second);
	return true;
}

/**
 * The cache: the same class gives the same type; other subobject classes give another payload struct; reinstancing a class the cache
 * holds -- a component class or only a slot class --, any component class (a composed record holds it, whether a type was made from it or
 * not), or only the class default object of one of those, drops every type (payloads included); reinstancing any other class drops
 * nothing. A class with a newer version found on lookup drops nothing (Generated.Structs.OutOfDateClass).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsCacheTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.Cache", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsCacheTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;
	// A map with entity metadata composes again on every invalidation (the invalidated handler), refilling the cache: a blank map holds none
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);

	// Every invalidation changes the record read revision (GetRecordReadRevision), and nothing else here does
	const uint32 RevisionBefore = GetRecordReadRevision();
	auto NumInvalidations = [RevisionBefore]() { return int32(GetRecordReadRevision() - RevisionBefore); };

	InvalidateGeneratedStructs();
	TestEqual(TEXT("Invalidation changes the revision"), NumInvalidations(), 1);
	TestEqual(TEXT("Invalidation empties the cache"), GetNumCachedGeneratedStructs(), 0);

	const UClass& TransformClass = *verse::transform_component::StaticClass();
	const FEntityMetaDataComponentHeader EmptyHeader;
	const UScriptStruct* Payload = GetPayloadStruct(TransformClass, EmptyHeader);
	const FString PayloadName = Payload->GetName();
	TestEqual(TEXT("One type cached (the header struct is fixed)"), GetNumCachedGeneratedStructs(), 1);
	TestTrue(TEXT("Cache hit: same payload struct"), GetPayloadStruct(TransformClass, EmptyHeader) == Payload);
	TestEqual(TEXT("Hits add nothing"), GetNumCachedGeneratedStructs(), 1);

	// A class the cache does not hold
	TMap<UObject*, UObject*> Unrelated;
	Unrelated.Add(UObject::StaticClass(), UObject::StaticClass());
	NotifyObjectsReinstanced(Unrelated);
	TestEqual(TEXT("Reinstancing another class drops nothing"), NumInvalidations(), 1);
	TestTrue(TEXT("Still the same type"), GetPayloadStruct(TransformClass, EmptyHeader) == Payload);

	// The component class itself
	TMap<UObject*, UObject*> Reinstanced;
	Reinstanced.Add(const_cast<UClass*>(&TransformClass), const_cast<UClass*>(&TransformClass));
	NotifyObjectsReinstanced(Reinstanced);
	TestEqual(TEXT("Reinstancing a cached class drops everything"), NumInvalidations(), 2);
	TestEqual(TEXT("Cache empty after reinstancing"), GetNumCachedGeneratedStructs(), 0);
	const UScriptStruct* NewPayload = GetPayloadStruct(TransformClass, EmptyHeader);
	TestTrue(TEXT("Cache miss after reinstancing: a new payload struct, same name"), NewPayload != Payload && NewPayload->GetName() == PayloadName);

	// A component class no type was made from: a composed record holds the class of every component it lists, values or not
	TMap<UObject*, UObject*> ComponentReinstanced;
	ComponentReinstanced.Add(verse::mesh_component::StaticClass(), verse::mesh_component::StaticClass());
	NotifyObjectsReinstanced(ComponentReinstanced);
	TestEqual(TEXT("Reinstancing a component class no type was made from drops everything"), NumInvalidations(), 3);

	// Only a cached class's default object: a map may hold the class default objects without their classes
	GetPayloadStruct(TransformClass, EmptyHeader);
	TMap<UObject*, UObject*> DefaultsReinstanced;
	UObject* TransformDefaults = TransformClass.GetDefaultObject();
	DefaultsReinstanced.Add(TransformDefaults, TransformDefaults);
	NotifyObjectsReinstanced(DefaultsReinstanced);
	TestEqual(TEXT("Reinstancing only a cached class's default object drops everything"), NumInvalidations(), 4);

	UClass* TruckMeshClass = nullptr;
	UClass* SecondMaterialClass = nullptr;
	if (!FindTruckMeshTestTypes(*this, TEXT("the slot class cases"), TruckMeshClass, SecondMaterialClass))
	{
		return true;
	}

	// Payload structs per slot classes
	const UClass& MeshClass = *TruckMeshClass;
	const FEntityMetaDataComponentHeader DefaultSlots = GetDefaultHeader(MeshClass);
	FEntityMetaDataComponentHeader OtherSlots = DefaultSlots;
	const TArray<const FProperty*> MeshSubObjectFields = GetSubObjectFields(MeshClass);
	const FProperty* const* TanSlot = MeshSubObjectFields.FindByPredicate([](const FProperty* Property) { return ::Verse::Names::UEPropToVerseFName(Property->GetFName()) == FName(TEXT("Tan")); });
	FEntityMetaDataSavedComponentSubObjectEntry* TanEntry = TanSlot != nullptr ? OtherSlots.SubObjects.Find(UE::EntityMetaData::Tests::GeneratedStructs::FieldPath((*TanSlot)->GetFName())) : nullptr;
	if (!TestNotNull(TEXT("Tan slot found"), TanEntry) || !TestTrue(TEXT("Tan's default class is not the second material class"), UE::EntityMetaData::Tests::GeneratedUtils::GetSubObjectClassPath(OtherSlots, UE::EntityMetaData::Tests::GeneratedStructs::FieldPath((*TanSlot)->GetFName())) != FSoftClassPath(SecondMaterialClass)))
	{
		return false;
	}
	OtherSlots.SubObjectClasses.Add(UE::EntityMetaData::Tests::GeneratedStructs::FieldPath((*TanSlot)->GetFName()), FSoftClassPath(SecondMaterialClass));
	const UScriptStruct* DefaultPayload = GetPayloadStruct(MeshClass, DefaultSlots);
	const UScriptStruct* OtherPayload = GetPayloadStruct(MeshClass, OtherSlots);
	const FString OtherPayloadName = OtherPayload->GetName();
	TestTrue(TEXT("Other slot classes, other payload struct"), DefaultPayload != OtherPayload && DefaultPayload->GetName() != OtherPayload->GetName());
	TestTrue(TEXT("Same slot classes, same payload struct"), GetPayloadStruct(MeshClass, DefaultSlots) == DefaultPayload);

	// Reinstancing only the slot class (a Verse rebuild reinstances every class of the rebuilt package) drops the payload structs too
	TMap<UObject*, UObject*> SlotReinstanced;
	SlotReinstanced.Add(const_cast<UClass*>(SecondMaterialClass), const_cast<UClass*>(SecondMaterialClass));
	const int32 Before = NumInvalidations();
	NotifyObjectsReinstanced(SlotReinstanced);
	TestEqual(TEXT("Reinstancing a slot class drops everything"), NumInvalidations(), Before + 1);
	const UScriptStruct* NewOtherPayload = GetPayloadStruct(MeshClass, OtherSlots);
	TestTrue(TEXT("The payload holding the reinstanced slot class is generated again"), NewOtherPayload != OtherPayload && NewOtherPayload->GetName() == OtherPayloadName);
	TestTrue(TEXT("Every other payload is generated again too"), GetPayloadStruct(MeshClass, DefaultSlots) != DefaultPayload);
	return true;
}

/**
 * Record paths (FEntityMetaDataRecordPath, the type of the keys of FEntityMetaDataComponentHeader::SubObjects and of the value property paths): "Tan",
 * "Tan.Dirt", "Details[D0]", "Details[D0].Scale", "Details[D0].Noise", "Details" and the empty path, each parsed into its segments and checked
 * with Num, GetLast, IsElement, GetParent, ToString, Child and Parse; element segments keyed by object name, named as one generated struct field
 * (TryMakeName) and parsed back from that name; paths built and split at any depth. Then, with the NestedSubObjects test types (VerseContent
 * plugin; not checked where it is not enabled), the naming of nested generated structs: every nested struct has the fixed name
 * (GetNestedStructName), whatever its class -- one class's generated structs for two sets of subobjects under the class's subobject, and the
 * generated structs of two classes, are layouts sharing that name, each in a layout package of its own under the generated structs package; no
 * struct redirect names the fixed name; the bytes of a nested struct hold the fixed short name and no layout package.
 * Property redirects mirrored onto two classes' generated structs stay apart under the shared name: one old property name, redirected to Scale
 * on the detail class and to Frequency on the noise class, maps to each type's own field, and bytes saved under the old name by structs of
 * the shared name in other packages read into both fields.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsSubObjectPathsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.SubObjectPaths", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsSubObjectPathsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Generated;

	// One row per kind of record path: Details is an array of subobjects with one element named D0, Tan and Dirt are subobject fields, Scale a
	// value. A null text stands for the empty path or no element.
	struct FRecordPathCase
	{
		const TCHAR* Path;
		int32 Num;
		const TCHAR* LastField;
		const TCHAR* LastElement;
		const TCHAR* ParentPath;
	};
	const FRecordPathCase Cases[] =
	{
		{ TEXT("Tan"), 1, TEXT("Tan"), nullptr, nullptr },
		{ TEXT("Tan.Dirt"), 2, TEXT("Dirt"), nullptr, TEXT("Tan") },
		{ TEXT("Details[D0]"), 1, TEXT("Details"), TEXT("D0"), nullptr },
		{ TEXT("Details[D0].Scale"), 2, TEXT("Scale"), nullptr, TEXT("Details[D0]") },
		{ TEXT("Details[D0].Noise"), 2, TEXT("Noise"), nullptr, TEXT("Details[D0]") },
		{ TEXT("Details"), 1, TEXT("Details"), nullptr, nullptr },
	};
	auto NameOf = [](const TCHAR* InText) { return InText != nullptr ? FName(InText) : FName(); };
	for (const FRecordPathCase& Case : Cases)
	{
		const FEntityMetaDataRecordPath Path = FEntityMetaDataRecordPath::Parse(Case.Path);
		auto Label = [&Case](const TCHAR* InWhat) { return FString::Printf(TEXT("Record path \"%s\": %s"), Case.Path, InWhat); };
		if (!TestEqual(*Label(TEXT("its number of segments")), Path.Num(), Case.Num))
		{
			continue;
		}
		const FEntityMetaDataRecordPathSegment& Last = Path.GetLast();
		TestEqual(*Label(TEXT("the field of its last segment")), Last.Field, NameOf(Case.LastField));
		TestEqual(*Label(TEXT("the element of its last segment (None: the field itself)")), Last.Element, NameOf(Case.LastElement));
		TestTrue(*Label(TEXT("IsElement says whether the last segment's element is set")), Last.IsElement() == (Case.LastElement != nullptr));
		TestEqual(*Label(TEXT("its parent's text")), Path.GetParent().ToString(), Case.ParentPath != nullptr ? FString(Case.ParentPath) : FString());
		TestEqual(*Label(TEXT("ToString gives the text back")), Path.ToString(), FString(Case.Path));
		TestTrue(*Label(TEXT("Join of its parent and last segment gives it back")), Path.GetParent().Join(Last) == Path);
		FName LastName;
		TestTrue(*Label(TEXT("the last segment makes one name")), Last.TryMakeName(LastName));
		const FEntityMetaDataRecordPathSegment Parsed(LastName);
		TestTrue(*Label(TEXT("The segment of the last segment's name (parsed) is the same segment")), Parsed.Field == Last.Field && Parsed.Element == Last.Element);
	}
	const FEntityMetaDataRecordPath ElementThenValue = FEntityMetaDataRecordPath::Parse(TEXT("Details[D0].Scale"));
	UTEST_EQUAL("Record path \"Details[D0].Scale\": two segments", ElementThenValue.Num(), 2);
	TestTrue(TEXT("Record path \"Details[D0].Scale\": its first segment is the element D0 of Details"), ElementThenValue[0].Field == FName(TEXT("Details")) && ElementThenValue[0].Element == FName(TEXT("D0")) && ElementThenValue[0].IsElement());
	FName ElementFieldName;
	TestTrue(TEXT("Record path \"Details[D0].Scale\": its first segment as one name is the whole segment text, the name of the element's generated struct field"), ElementThenValue[0].TryMakeName(ElementFieldName) && ElementFieldName == FName(TEXT("Details[D0]")));
	int32 NumVisited = 0;
	for (const FEntityMetaDataRecordPathSegment& Visited : ElementThenValue)
	{
		NumVisited += Visited.Field.IsNone() ? 0 : 1;
	}
	TestEqual(TEXT("Record path \"Details[D0].Scale\": range-for visits both segments"), NumVisited, 2);

	const FEntityMetaDataRecordPath EmptyPath;
	TestTrue(TEXT("The empty path: no segment, an empty parent, an empty text"), EmptyPath.IsEmpty() && EmptyPath.Num() == 0 && EmptyPath.GetParent().IsEmpty() && EmptyPath.ToString().IsEmpty());
	TestTrue(TEXT("Record path of an empty text: no segment"), FEntityMetaDataRecordPath::Parse(FStringView()).IsEmpty());
	TestEqual(TEXT("Record path \"Tan..Dirt\": empty parts are skipped"), FEntityMetaDataRecordPath::Parse(TEXT("Tan..Dirt")).ToString(), FString(TEXT("Tan.Dirt")));
	const FEntityMetaDataRecordPathSegment NoneSegment((FName()));
	TestTrue(TEXT("Parse of None: Field None, Element None"), NoneSegment.Field.IsNone() && NoneSegment.Element.IsNone() && !NoneSegment.IsElement());
	TestEqual(TEXT("A child of the empty path is the segment alone"), FEntityMetaDataRecordPath().Join(FName(TEXT("Tan"))).ToString(), FString(TEXT("Tan")));
	TestEqual(TEXT("A child of a path and a field segment"), FEntityMetaDataRecordPath::Parse(TEXT("Tan")).Join(FName(TEXT("Dirt"))).ToString(), FString(TEXT("Tan.Dirt")));
	TestEqual(TEXT("A child of the empty path and an element segment"), FEntityMetaDataRecordPath().Join(FName(TEXT("Details")), FName(TEXT("D0"))).ToString(), FString(TEXT("Details[D0]")));

	const FEntityMetaDataRecordPathSegment Element(FName(TEXT("Details")), FName(TEXT("Details_1_Details")));
	FName ElementName;
	TestTrue(TEXT("An element segment is the array field with the element's object name"), Element.TryMakeName(ElementName) && ElementName.ToString() == TEXT("Details[Details_1_Details]"));
	const FEntityMetaDataRecordPathSegment ElementSegment = FEntityMetaDataRecordPathSegment::Parse(FStringView(ElementName.ToString()));
	TestTrue(TEXT("An element segment parses back into its field and element name"), ElementSegment.Field == FName(TEXT("Details")) && ElementSegment.Element == FName(TEXT("Details_1_Details")));
	const FEntityMetaDataRecordPathSegment FieldSegment = FEntityMetaDataRecordPathSegment::Parse(FStringView(TEXT("Detail")));
	TestTrue(TEXT("A field segment has no element name"), FieldSegment.Field == FName(TEXT("Detail")) && FieldSegment.Element.IsNone());

	const FEntityMetaDataRecordPath Deep = FEntityMetaDataRecordPath(Element).Join(FName(TEXT("Noise")));
	TestEqual(TEXT("Paths are written with dots under elements"), Deep.ToString(), FString(TEXT("Details[Details_1_Details].Noise")));
	TestTrue(TEXT("The parent of a path under an element is the element's path"), Deep.GetParent() == FEntityMetaDataRecordPath(Element));
	TestEqual(TEXT("The last segment of a path under an element"), Deep.GetLast().Field, FName(TEXT("Noise")));
	const FEntityMetaDataRecordPath UnderComponent = FEntityMetaDataRecordPath::Parse(TEXT("Detail"));
	TestTrue(TEXT("A path under the component has an empty parent"), UnderComponent.GetParent().IsEmpty() && UnderComponent.GetLast().Field == FName(TEXT("Detail")));

	auto FindClass = [](const TCHAR* Name) -> UClass*
	{
		return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(Name);
	};
	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the layout of the nested subobject test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindClass(TEXT("entity_metadata_nested_detail"));
	UClass* NoiseClass = FindClass(TEXT("entity_metadata_nested_noise"));
	UTEST_NOT_NULL("The nested subobject test type entity_metadata_nested_holder_component of the VerseContent plugin", HolderClass);
	UTEST_NOT_NULL("The nested subobject test type entity_metadata_nested_detail of the VerseContent plugin", DetailClass);
	UTEST_NOT_NULL("The nested subobject test type entity_metadata_nested_noise of the VerseContent plugin", NoiseClass);
	// The generated structs need fields: the holder records every editable field of the test types, at every depth, as the NestedSubObjects
	// test's rules do (registered for this test only, when the holder has no rules yet; the same rules whichever test registers them)
	UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules HolderRules;
	if (UE::EntityMetaData::Rules::FindComponentRecordRulesClass(*HolderClass) == nullptr)
	{
		HolderRules = UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules([FindClass]() -> const UClass* { return FindClass(TEXT("entity_metadata_nested_holder_component")); }, [](const UObject&)
		{
			UE::EntityMetaData::Rules::FComponentRecordRules RecordRules;
			RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return Property.HasAnyPropertyFlags(CPF_Edit) && Property.GetOwnerClass() != nullptr && Property.GetOwnerClass()->GetName().Contains(TEXT("entity_metadata_nested_")); };
			return RecordRules;
		});
		UE::EntityMetaData::Tests::Hooks::NotifyComponentRecordRulesChanged();
	}
	auto FindField = [](const UClass& Class, const TCHAR* VerseName) -> const FProperty*
	{
		for (TFieldIterator<FProperty> It(&Class); It; ++It)
		{
			if (::Verse::Names::UEPropToVerseFName(It->GetFName()) == FName(VerseName))
			{
				return *It;
			}
		}
		return nullptr;
	};
	const FProperty* DetailField = FindField(*HolderClass, TEXT("Detail"));
	const FProperty* NoiseField = FindField(*DetailClass, TEXT("Noise"));
	UTEST_NOT_NULL("The test types have their fields: Detail", DetailField);
	UTEST_NOT_NULL("The test types have their fields: Noise", NoiseField);

	FEntityMetaDataComponentHeader WithNoise;
	const FEntityMetaDataRecordPath DetailFieldPath = UE::EntityMetaData::Tests::GeneratedStructs::FieldPath(DetailField->GetFName());
	const FEntityMetaDataRecordPath NoisePath = DetailFieldPath.Join(NoiseField->GetFName());
	FEntityMetaDataSavedComponentSubObjectEntry& Detail = WithNoise.SubObjects.Add(DetailFieldPath);
	WithNoise.SubObjectClasses.Add(DetailFieldPath, FSoftClassPath(DetailClass));
	Detail.SubObjectName = TEXT("Detail");
	FEntityMetaDataSavedComponentSubObjectEntry& Noise = WithNoise.SubObjects.Add(NoisePath);
	WithNoise.SubObjectClasses.Add(NoisePath, FSoftClassPath(NoiseClass));
	Noise.SubObjectName = TEXT("Noise");
	FEntityMetaDataComponentHeader WithoutNoise = WithNoise;
	WithoutNoise.SubObjects.Remove(NoisePath);
	WithoutNoise.SubObjectClasses.Remove(NoisePath);

	const UScriptStruct* DetailWithNoise = GetGeneratedStruct(*HolderClass, WithNoise, DetailFieldPath);
	const UScriptStruct* DetailWithoutNoise = GetGeneratedStruct(*HolderClass, WithoutNoise, DetailFieldPath);
	UTEST_NOT_NULL("The detail's generated struct with the noise was made", DetailWithNoise);
	UTEST_NOT_NULL("The detail's generated struct without the noise was made", DetailWithoutNoise);
	TestTrue(TEXT("Two sets of subobjects below give two layouts"), DetailWithNoise != DetailWithoutNoise);
	TestEqual(TEXT("The layouts share the name a nested struct's tag saves"), DetailWithNoise->GetFName(), DetailWithoutNoise->GetFName());
	TestTrue(TEXT("Each layout lives in a package of its own"), DetailWithNoise->GetPackage() != DetailWithoutNoise->GetPackage());
	TestTrue(TEXT("Both are generated structs, under the generated structs package's path"), IsGeneratedStruct(*DetailWithNoise) && IsGeneratedStruct(*DetailWithoutNoise) && DetailWithNoise->GetPackage()->GetName().StartsWith(GetGeneratedStructsPackage()->GetName() + TEXT("/")));
	TestEqual(TEXT("The same header gives the same type"), GetGeneratedStruct(*HolderClass, WithNoise, DetailFieldPath), DetailWithNoise);
	const UScriptStruct* PayloadWithNoise = GetPayloadStruct(*HolderClass, WithNoise);
	const UScriptStruct* PayloadWithoutNoise = GetPayloadStruct(*HolderClass, WithoutNoise);
	UTEST_NOT_NULL("The payload struct with the noise was made", PayloadWithNoise);
	UTEST_NOT_NULL("The payload struct without the noise was made", PayloadWithoutNoise);
	TestTrue(TEXT("Payload structs (never saved by name) keep a name per layout, in the generated structs package"), PayloadWithNoise != nullptr && PayloadWithoutNoise != nullptr && PayloadWithNoise->GetFName() != PayloadWithoutNoise->GetFName() && PayloadWithNoise->GetPackage() == GetGeneratedStructsPackage());

	// Every nested struct has the fixed name, whatever its class
	const UScriptStruct* NoiseType = GetGeneratedStruct(*HolderClass, WithNoise, NoisePath);
	UTEST_NOT_NULL("The noise's generated struct was made", NoiseType);
	TestEqual(TEXT("A nested struct has the fixed name"), DetailWithNoise->GetFName(), GetNestedStructName());
	TestEqual(TEXT("The generated struct of another class has the same name"), NoiseType->GetFName(), GetNestedStructName());
	TestTrue(TEXT("The generated structs of two classes live in packages of their own"), NoiseType->GetPackage() != DetailWithNoise->GetPackage() && NoiseType->GetPackage() != DetailWithoutNoise->GetPackage());
	TestTrue(TEXT("The source class of each is its own class"), GetGeneratedStructSourceClass(*NoiseType) == NoiseClass && GetGeneratedStructSourceClass(*DetailWithNoise) == DetailClass);
	TestFalse(TEXT("No struct redirect names the nested struct name"), IsNestedStructNameRedirected());
	// The names hold their classes: the payload its component class, a nested struct's layout package the rules class and its own class
	const UClass* HolderRulesClass = UE::EntityMetaData::Rules::FindComponentRecordRulesClass(*HolderClass);
	TestTrue(TEXT("The payload's name starts with EntityMetaData_V_ and the component class"), PayloadWithNoise->GetName().StartsWith(TEXT("EntityMetaData_V_") + HolderClass->GetName() + TEXT("_")));
	TestTrue(TEXT("A nested struct's layout package is named EntityMetaData_N_, the rules class, then the subobject class"), HolderRulesClass != nullptr && DetailWithNoise->GetPackage()->GetName().StartsWith(GetGeneratedStructsPackage()->GetName() / TEXT("EntityMetaData_N_") + HolderRulesClass->GetName() + TEXT("_") + DetailClass->GetName() + TEXT("_")));
	TestTrue(TEXT("Another class's layout package names that class"), HolderRulesClass != nullptr && NoiseType->GetPackage()->GetName().StartsWith(GetGeneratedStructsPackage()->GetName() / TEXT("EntityMetaData_N_") + HolderRulesClass->GetName() + TEXT("_") + NoiseClass->GetName() + TEXT("_")));

	// The bytes of a payload holding nested structs: the fixed short name in their struct tags (in the record's names), no layout package path
	const FProperty* ScaleField = FindField(*DetailClass, TEXT("Scale"));
	const FProperty* FrequencyField = FindField(*NoiseClass, TEXT("Frequency"));
	UTEST_NOT_NULL("The test types have Scale", ScaleField);
	UTEST_NOT_NULL("The test types have Frequency", FrequencyField);
	auto NestedValue = [](const UScriptStruct& Type, void* Data, FName Field, const UScriptStruct*& OutType) -> void*
	{
		const FStructProperty* StructField = CastField<FStructProperty>(Type.FindPropertyByName(Field));
		OutType = StructField != nullptr ? StructField->Struct.Get() : nullptr;
		return StructField != nullptr ? StructField->ContainerPtrToValuePtr<void>(Data) : nullptr;
	};
	auto DoubleAt = [](const UScriptStruct* Type, const void* Data, FName Field) -> double
	{
		const FDoubleProperty* Property = Type != nullptr && Data != nullptr ? CastField<FDoubleProperty>(Type->FindPropertyByName(Field)) : nullptr;
		return Property != nullptr ? Property->GetPropertyValue_InContainer(Data) : -1.0;
	};
	auto HoldsString = [](const TArray<uint8>& Bytes, const FString& Text)
	{
		const FTCHARToUTF8 Utf8(*Text);
		for (int32 Index = 0; Index + Utf8.Length() <= Bytes.Num(); ++Index)
		{
			if (FMemory::Memcmp(Bytes.GetData() + Index, Utf8.Get(), Utf8.Length()) == 0)
			{
				return true;
			}
		}
		return false;
	};
	{
		FInstancedStruct Value(PayloadWithNoise);
		const FInstancedStruct Defaults(PayloadWithNoise);
		const UScriptStruct* DetailValueType = nullptr;
		void* DetailValue = NestedValue(*PayloadWithNoise, Value.GetMutableMemory(), DetailField->GetFName(), DetailValueType);
		UTEST_TRUE("The payload holds the detail's value", DetailValue != nullptr && DetailValueType == DetailWithNoise);
		CastFieldChecked<FDoubleProperty>(DetailWithNoise->FindPropertyByName(ScaleField->GetFName()))->SetPropertyValue_InContainer(DetailValue, 3.0);
		FOverriddenPropertySet Overrides;
		Overrides.GetRootOverriddenPropertyNode().SetOperation(EOverriddenPropertyOperation::Replace);
		TArray<uint8> Bytes;
		UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables RecordTables;
		UTEST_TRUE("The payload was written", EncodeStructDelta(*PayloadWithNoise, Value.GetMutableMemory(), Defaults.GetMemory(), Overrides, RecordTables.Tables, Bytes));
		TestTrue(TEXT("The record's names hold the fixed nested struct name"), RecordTables.NameTable.Contains(GetNestedStructName()));
		TestFalse(TEXT("The bytes hold no generated structs package path"), HoldsString(Bytes, GetGeneratedStructsPackage()->GetName()) || RecordTables.NameTable.Contains(GetGeneratedStructsPackage()->GetFName()));
		// Neither readable name is saved: the payload struct is the container the bytes are of, and a nested value's tag holds the fixed name
		const FString LayoutPackageName = FPackageName::GetShortName(DetailWithNoise->GetPackage()->GetName());
		TestFalse(TEXT("Neither the bytes nor the record's names hold the payload struct's name"), HoldsString(Bytes, PayloadWithNoise->GetName()) || RecordTables.NameTable.Contains(PayloadWithNoise->GetFName()));
		TestFalse(TEXT("Neither the bytes nor the record's names hold a nested struct's layout package name"), HoldsString(Bytes, LayoutPackageName) || RecordTables.NameTable.Contains(FName(*LayoutPackageName)) || RecordTables.NameTable.ContainsByPredicate([](FName Name) { return Name.ToString().StartsWith(TEXT("EntityMetaData_")); }));
	}

	// Property redirects of two classes under the shared name: one old name, redirected to each class's own property
	const FName OldName(TEXT("SubObjectPathsTest_SharedOldName"));
	TArray<FCoreRedirect> Redirects;
	Redirects.Emplace(ECoreRedirectFlags::Type_Property, DetailClass->GetPathName() + TEXT(":") + OldName.ToString(), DetailClass->GetPathName() + TEXT(":") + ScaleField->GetName());
	Redirects.Emplace(ECoreRedirectFlags::Type_Property, NoiseClass->GetPathName() + TEXT(":") + OldName.ToString(), NoiseClass->GetPathName() + TEXT(":") + FrequencyField->GetName());
	FCoreRedirects::AddRedirectList(Redirects, TEXT("EntityMetaDataSubObjectPathsTest"));
	ON_SCOPE_EXIT
	{
		FCoreRedirects::RemoveRedirectList(Redirects, TEXT("EntityMetaDataSubObjectPathsTest"));
		InvalidateGeneratedStructs();
	};
	InvalidateGeneratedStructs();
	const UScriptStruct* Payload = GetPayloadStruct(*HolderClass, WithNoise);
	const UScriptStruct* DetailType = GetGeneratedStruct(*HolderClass, WithNoise, DetailFieldPath);
	const UScriptStruct* NoiseValueType = GetGeneratedStruct(*HolderClass, WithNoise, NoisePath);
	UTEST_NOT_NULL("The payload struct was generated again", Payload);
	UTEST_NOT_NULL("The detail's generated struct was generated again", DetailType);
	UTEST_NOT_NULL("The noise's generated struct was generated again", NoiseValueType);
	UTEST_TRUE("The types were generated again", DetailType->GetFName() == NoiseValueType->GetFName());
	TestEqual(TEXT("The old name maps to Scale on the detail's generated struct"), FProperty::FindRedirectedPropertyName(DetailType, OldName), ScaleField->GetFName());
	TestEqual(TEXT("The old name maps to Frequency on the noise's generated struct"), FProperty::FindRedirectedPropertyName(NoiseValueType, OldName), FrequencyField->GetFName());

	// Bytes saved under the old name by structs of the shared name in other packages (as a record saved before the rename holds them)
	auto MakeOldPackage = [](const TCHAR* Name)
	{
		UPackage* Package = CreatePackage(*(GetGeneratedStructsPackage()->GetName() / Name));
		Package->SetFlags(RF_Transient);
		return Package;
	};
	const UScriptStruct* OldNoise = MakeGeneratedStruct(GetNestedStructName().ToString(), [&](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		OutFields.Add(new FDoubleProperty(&InOwner, OldName));
	}, MakeOldPackage(TEXT("SubObjectPathsTest_OldNoise")));
	const UScriptStruct* OldDetail = MakeGeneratedStruct(GetNestedStructName().ToString(), [&](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		OutFields.Add(new FDoubleProperty(&InOwner, OldName));
		FStructProperty* Noise = new FStructProperty(&InOwner, NoiseField->GetFName());
		Noise->Struct = const_cast<UScriptStruct*>(OldNoise);
		OutFields.Add(Noise);
	}, MakeOldPackage(TEXT("SubObjectPathsTest_OldDetail")));
	const UScriptStruct* OldPayload = MakeGeneratedStruct(MakeGeneratedStructName(TEXT("Test"), TEXT("SubObjectPathsOldPayload")), [&](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		FStructProperty* Detail = new FStructProperty(&InOwner, DetailField->GetFName());
		Detail->Struct = const_cast<UScriptStruct*>(OldDetail);
		OutFields.Add(Detail);
	});
	FInstancedStruct OldValue(OldPayload);
	const FInstancedStruct OldDefaults(OldPayload);
	const UScriptStruct* OldDetailType = nullptr;
	void* OldDetailValue = NestedValue(*OldPayload, OldValue.GetMutableMemory(), DetailField->GetFName(), OldDetailType);
	const UScriptStruct* OldNoiseType = nullptr;
	void* OldNoiseValue = OldDetailValue != nullptr ? NestedValue(*OldDetail, OldDetailValue, NoiseField->GetFName(), OldNoiseType) : nullptr;
	UTEST_TRUE("The old structs nest", OldDetailValue != nullptr && OldNoiseValue != nullptr);
	CastFieldChecked<FDoubleProperty>(OldDetail->FindPropertyByName(OldName))->SetPropertyValue_InContainer(OldDetailValue, 5.0);
	CastFieldChecked<FDoubleProperty>(OldNoise->FindPropertyByName(OldName))->SetPropertyValue_InContainer(OldNoiseValue, 7.0);
	FOverriddenPropertySet OldOverrides;
	OldOverrides.GetRootOverriddenPropertyNode().SetOperation(EOverriddenPropertyOperation::Replace);
	TArray<uint8> OldBytes;
	UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables OldTables;
	UTEST_TRUE("The old values were written", EncodeStructDelta(*OldPayload, OldValue.GetMutableMemory(), OldDefaults.GetMemory(), OldOverrides, OldTables.Tables, OldBytes));

	FInstancedStruct Read(Payload);
	const FInstancedStruct ReadParent(Payload);
	FOverriddenPropertySet ReadOverrides;
	UTEST_TRUE("The old values were read into the current types", DecodeStructDelta(*Payload, ReadParent.GetMemory(), OldBytes, OldTables.Tables, Read.GetMutableMemory(), ReadOverrides));
	const UScriptStruct* ReadDetailType = nullptr;
	void* ReadDetail = NestedValue(*Payload, Read.GetMutableMemory(), DetailField->GetFName(), ReadDetailType);
	const UScriptStruct* ReadNoiseType = nullptr;
	void* ReadNoise = ReadDetail != nullptr && ReadDetailType != nullptr ? NestedValue(*ReadDetailType, ReadDetail, NoiseField->GetFName(), ReadNoiseType) : nullptr;
	TestEqual(TEXT("The value saved under the old name reads into the detail's Scale"), DoubleAt(ReadDetailType, ReadDetail, ScaleField->GetFName()), 5.0);
	TestEqual(TEXT("The value saved under the old name reads into the noise's Frequency"), DoubleAt(ReadNoiseType, ReadNoise, FrequencyField->GetFName()), 7.0);
	return true;
}

/**
 * Three nested arrays of subobjects (Details[D0].Layers[L0].Points[P0], in memory): each generated struct holds exactly the elements directly
 * under its own arrays. A deeper path also starts with "Details[" and ends with ']': such a path is for its own element's generated struct to
 * hold, never an element of the outer array. The paths the rules record reach the deepest property under its full path: a level whose header
 * lists that property among its unrecorded saved values is found to have the property recorded since (CollectStaleFields), under
 * its full path.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsNestedElementArraysTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.NestedElementArrays", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsNestedElementArraysTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const UClass& HolderClass = *UEntityMetaDataTestArrayHolder::StaticClass();
	const FScopedTestRules Rules(HolderClass);
	FEntityMetaDataComponentHeader Header;
	AddHeaderEntry(TEXT("Details[D0]"), *UEntityMetaDataTestDetail::StaticClass(), TEXT("D0"), Header);
	AddHeaderEntry(TEXT("Details[D1]"), *UEntityMetaDataTestDetail::StaticClass(), TEXT("D1"), Header);
	AddHeaderEntry(TEXT("Details[D0].Layers[L0]"), *UEntityMetaDataTestLayer::StaticClass(), TEXT("L0"), Header);
	AddHeaderEntry(TEXT("Details[D0].Layers[L0].Points[P0]"), *UEntityMetaDataTestPoint::StaticClass(), TEXT("P0"), Header);
	AddHeaderEntry(TEXT("Details[D0].Layers[L0].Points[P1]"), *UEntityMetaDataTestPoint::StaticClass(), TEXT("P1"), Header);

	const UScriptStruct* Payload = GetPayloadStruct(HolderClass, Header);
	const UScriptStruct* Detail = GetGeneratedStruct(HolderClass, Header, TextPath(TEXT("Details[D0]")));
	const UScriptStruct* OtherDetail = GetGeneratedStruct(HolderClass, Header, TextPath(TEXT("Details[D1]")));
	const UScriptStruct* Layer = GetGeneratedStruct(HolderClass, Header, TextPath(TEXT("Details[D0].Layers[L0]")));
	const UScriptStruct* Point = GetGeneratedStruct(HolderClass, Header, TextPath(TEXT("Details[D0].Layers[L0].Points[P0]")));
	UTEST_NOT_NULL("The payload struct was made", Payload);
	UTEST_NOT_NULL("The generated struct of Details[D0] was made", Detail);
	UTEST_NOT_NULL("The generated struct of Details[D1] was made", OtherDetail);
	UTEST_NOT_NULL("The generated struct of Details[D0].Layers[L0] was made", Layer);
	UTEST_NOT_NULL("The generated struct of Details[D0].Layers[L0].Points[P0] was made", Point);

	TestEqual(TEXT("The payload holds the elements of Details only"), DescribeElementFields(Payload), FString(TEXT("Details[D0], Details[D1]")));
	TestEqual(TEXT("Details[D0] holds the elements of its Layers only"), DescribeElementFields(Detail), FString(TEXT("Layers[L0]")));
	TestEqual(TEXT("Details[D1] holds no element"), DescribeElementFields(OtherDetail), FString());
	TestEqual(TEXT("Layers[L0] holds the elements of its Points"), DescribeElementFields(Layer), FString(TEXT("Points[P0], Points[P1]")));
	TestEqual(TEXT("A point holds no element"), DescribeElementFields(Point), FString());
	const FStructProperty* DetailField = CastField<FStructProperty>(Payload->FindPropertyByName(TEXT("Details[D0]")));
	const FStructProperty* LayerField = CastField<FStructProperty>(Detail->FindPropertyByName(TEXT("Layers[L0]")));
	TestTrue(TEXT("The payload's element field is the element's generated struct"), DetailField != nullptr && DetailField->Struct == Detail);
	TestTrue(TEXT("The detail's element field is the layer's generated struct"), LayerField != nullptr && LayerField->Struct == Layer);
	TestNotNull(TEXT("The payload holds the element list of Details"), CastField<FArrayProperty>(Payload->FindPropertyByName(TEXT("Details"))));
	TestNotNull(TEXT("The layer holds the element list of Points"), CastField<FArrayProperty>(Layer->FindPropertyByName(TEXT("Points"))));
	TestNotNull(TEXT("A point holds X"), Point->FindPropertyByName(TEXT("X")));

	const FProperty* UnrecordedField = FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GetUnrecordedSavedValuesFieldName());
	UTEST_NOT_NULL("The header's unrecorded saved values field", UnrecordedField);
	UnrecordedField->ContainerPtrToValuePtr<TArray<uint32>>(&Header)->Add(HashPropertyPath(TEXT("Details[D0].Layers[L0].Points[P1].X")));
	TArray<FEntityMetaDataRecordPath> RecordedSince;
	TestTrue(TEXT("A value saved unrecorded at the deepest path is recorded now"), UE::EntityMetaData::Compose::CollectStaleFields(HolderClass, &Header, RecordedSince));
	TestTrue(TEXT("The recorded paths reach the deepest property under its full path"), RecordedSince.Contains(TextPath(TEXT("Details[D0].Layers[L0].Points[P1].X"))));
	return true;
}

/**
 * A class replaced by a newer version (CLASS_NewerVersionExists, set in place for the check) counts as no class: the lookups return none,
 * and no lookup drops the generated structs, which callers may hold values or defaults of (a lookup that dropped them freed the defaults
 * level ConvertPayload was reading). The types made before stay cached and are found again once the class is current.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsOutOfDateClassTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.OutOfDateClass", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsOutOfDateClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	UClass& HolderClass = *UEntityMetaDataTestArrayHolder::StaticClass();
	UClass& DetailClass = *UEntityMetaDataTestDetail::StaticClass();
	const FScopedTestRules Rules(HolderClass);
	FEntityMetaDataComponentHeader Header;
	AddHeaderEntry(TEXT("Details[D0]"), DetailClass, TEXT("D0"), Header);
	const FEntityMetaDataComponentHeader EmptyHeader;
	const UScriptStruct* Payload = GetPayloadStruct(HolderClass, Header);
	const UScriptStruct* TransformPayload = GetPayloadStruct(*verse::transform_component::StaticClass(), EmptyHeader);
	UTEST_NOT_NULL("The payload struct was generated", Payload);
	UTEST_NOT_NULL("The transform payload struct was generated", TransformPayload);

	// Every invalidation changes the record read revision (GetRecordReadRevision), and nothing else here does
	const uint32 RevisionBefore = GetRecordReadRevision();
	auto NumInvalidations = [RevisionBefore]() { return int32(GetRecordReadRevision() - RevisionBefore); };

	// The component class replaced
	{
		const bool bWasFlagged = HolderClass.HasAnyClassFlags(CLASS_NewerVersionExists);
		HolderClass.ClassFlags |= CLASS_NewerVersionExists;
		ON_SCOPE_EXIT { if (!bWasFlagged) { HolderClass.ClassFlags &= ~CLASS_NewerVersionExists; } };
		for (int32 Lookup = 0; Lookup < 3; ++Lookup)
		{
			TestNull(*FString::Printf(TEXT("Lookup %d: a replaced component class has no payload struct"), Lookup), GetPayloadStruct(HolderClass, Header));
		}
		FTopLevelAssetPath RedirectedPath;
		TestNull(TEXT("A replaced class is not found at its path"), FindClassFollowingRedirects(FTopLevelAssetPath(&HolderClass), RedirectedPath));
		TestEqual(TEXT("Looking a replaced component class up drops no generated struct"), NumInvalidations(), 0);
		TestTrue(TEXT("Another class's type is still the cached one"), GetPayloadStruct(*verse::transform_component::StaticClass(), EmptyHeader) == TransformPayload);
	}

	// A subobject class the header names replaced
	{
		const bool bWasFlagged = DetailClass.HasAnyClassFlags(CLASS_NewerVersionExists);
		DetailClass.ClassFlags |= CLASS_NewerVersionExists;
		ON_SCOPE_EXIT { if (!bWasFlagged) { DetailClass.ClassFlags &= ~CLASS_NewerVersionExists; } };
		TestNull(TEXT("A header entry naming a replaced class finds no class"), Header.FindSubObjectClass(TextPath(TEXT("Details[D0]"))));
		TestNull(TEXT("A payload whose subobject class is replaced has no type"), GetPayloadStruct(HolderClass, Header));
		TestEqual(TEXT("Looking a replaced subobject class up drops no generated struct"), NumInvalidations(), 0);
	}

	TestTrue(TEXT("Once current again, the class finds the type made before"), GetPayloadStruct(HolderClass, Header) == Payload);
	TestEqual(TEXT("Nothing was dropped"), NumInvalidations(), 0);
	return true;
}

/**
 * Record rules registered once a type exists for their class reach the type: here the rules of UEntityMetaDataTestTank record Armor;
 * rules registered later for its subclass UEntityMetaDataTestFastTank, with no Tests::Hooks::NotifyComponentRecordRulesChanged, record Speed too, and
 * the subclass's payload struct then holds Speed (a new type, since the type made before held Armor alone).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsLateRecordRulesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.LateRecordRules", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsLateRecordRulesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const UClass& TankClass = *UEntityMetaDataTestTank::StaticClass();
	const UClass& FastTankClass = *UEntityMetaDataTestFastTank::StaticClass();
	const FName Armor = GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestTank, Armor);
	const FName Speed = GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestTank, Speed);
	const FScopedTestRules Rules(TankClass, [Armor](const FProperty& Property) { return Property.GetFName() == Armor; });
	const FEntityMetaDataComponentHeader EmptyHeader;
	const UScriptStruct* Before = GetPayloadStruct(FastTankClass, EmptyHeader);
	UTEST_TRUE("The subclass's type holds Armor alone", Before != nullptr && Before->FindPropertyByName(Armor) != nullptr && Before->FindPropertyByName(Speed) == nullptr);

	// The rules registered next apply to the subclass during this run only: they are unregistered when the test returns (before the rules of
	// UEntityMetaDataTestTank are), and the types made from them are dropped then
	const UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules FastTankRules([]() -> const UClass* { return UEntityMetaDataTestFastTank::StaticClass(); }, [Armor, Speed](const UObject&)
	{
		UE::EntityMetaData::Rules::FComponentRecordRules LateRules;
		LateRules.ShouldRecord = [Armor, Speed](const UObject&, const FProperty& Property) { return Property.GetFName() == Armor || Property.GetFName() == Speed; };
		return LateRules;
	});

	TestTrue(TEXT("The rules record Speed now"), UE::EntityMetaData::Generated::GetRecordedProperties(FastTankClass).ContainsByPredicate([Speed](const FProperty* Property) { return Property->GetFName() == Speed; }));
	const UScriptStruct* After = GetPayloadStruct(FastTankClass, EmptyHeader);
	TestTrue(TEXT("The subclass's type holds Speed: the rules registered late reached it"), After != nullptr && After->FindPropertyByName(Speed) != nullptr);
	TestTrue(TEXT("It is a new type"), After != Before);
	return true;
}

/**
 * The recorded properties of a subobject of its component's own class are a subobject's: GetRecordedProperties and GetSubObjectFieldsOf
 * decide by the subobject property path, not by comparing the object's class with the component's.
 *
 * Shown with rules registered for UEntityMetaDataTestSelfNest that make their rules from the object they are given: Weight always, and
 * Inner too when that object is a UEntityMetaDataTestFastSelfNest. UEntityMetaDataTestFastSelfNest stands for the component class, and its
 * subobject at "Inner" is a UEntityMetaDataTestFastSelfNest too:
 *   - the component (None path): rules made from UEntityMetaDataTestFastSelfNest's default object record Weight and Inner, and Inner is its
 *     subobject field;
 *   - the subobject at "Inner": rules made from the rules class's default object (UEntityMetaDataTestSelfNest's) record Weight alone, and
 *     it has no subobject field. Deciding by class equality gave it the component's Weight and Inner, so the walks of the capture went on
 *     into "Inner.Inner" while its generated struct held no Inner.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsRecordedPropertiesByPathTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.RecordedPropertiesByPath", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsRecordedPropertiesByPathTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	const UClass& FastClass = *UEntityMetaDataTestFastSelfNest::StaticClass();
	const FName Weight = GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestSelfNest, Weight);
	const FName Inner = GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestSelfNest, Inner);
	UTEST_NULL("UEntityMetaDataTestSelfNest has no rules outside a test", Rules::FindComponentRecordRulesClass(FastClass));
	const Tests::Hooks::FScopedComponentRecordRules SelfNestRules([]() -> const UClass* { return UEntityMetaDataTestSelfNest::StaticClass(); }, [Weight, Inner](const UObject& InRulesObject)
	{
		const bool bFast = InRulesObject.IsA<UEntityMetaDataTestFastSelfNest>();
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [Weight, Inner, bFast](const UObject&, const FProperty& Property) { return Property.GetFName() == Weight || (bFast && Property.GetFName() == Inner); };
		return RecordRules;
	});
	UTEST_TRUE("The rules apply to the subclass", Rules::FindComponentRecordRulesClass(FastClass) == UEntityMetaDataTestSelfNest::StaticClass());

	auto Describe = [](const TArray<const FProperty*>& Properties)
	{
		TArray<FString> Names;
		for (const FProperty* Property : Properties)
		{
			Names.Add(Property->GetName());
		}
		Names.Sort();
		return FString::Join(Names, TEXT(", "));
	};
	const FEntityMetaDataRecordPath InnerPath = UE::EntityMetaData::Tests::GeneratedStructs::FieldPath(Inner);
	TestEqual(TEXT("The component: Inner and Weight"), Describe(Generated::GetRecordedProperties(FastClass)), FString(TEXT("Inner, Weight")));
	TestEqual(TEXT("The component, by its None path: the same"), Describe(Generated::GetRecordedProperties(FastClass, FastClass, FEntityMetaDataRecordPath())), FString(TEXT("Inner, Weight")));
	TestEqual(TEXT("A subobject of the component's class: Weight alone"), Describe(Generated::GetRecordedProperties(FastClass, FastClass, InnerPath)), FString(TEXT("Weight")));
	TestEqual(TEXT("The component's subobject fields: Inner"), Describe(Generated::GetSubObjectFieldsOf(FastClass, FastClass, FEntityMetaDataRecordPath())), FString(TEXT("Inner")));
	TestEqual(TEXT("GetSubObjectFields agrees"), Describe(Generated::GetSubObjectFields(FastClass)), FString(TEXT("Inner")));
	TestEqual(TEXT("The subobject of the component's class has no subobject field"), Describe(Generated::GetSubObjectFieldsOf(FastClass, FastClass, InnerPath)), FString());

	// The generated structs follow the same rule: the payload holds Inner, the subobject's nested struct holds Weight alone
	FEntityMetaDataComponentHeader Header;
	FEntityMetaDataSavedComponentSubObjectEntry& Entry = Header.SubObjects.Add(InnerPath);
	Entry.SubObjectName = TEXT("Inner");
	Header.SubObjectClasses.Add(InnerPath, FSoftClassPath(&FastClass));
	const UScriptStruct* Payload = Generated::GetPayloadStruct(FastClass, Header);
	const UScriptStruct* InnerType = Generated::GetGeneratedStruct(FastClass, Header, InnerPath);
	UTEST_NOT_NULL("The payload struct was made", Payload);
	UTEST_NOT_NULL("The subobject's nested struct was made", InnerType);
	const FStructProperty* InnerField = CastField<FStructProperty>(Payload->FindPropertyByName(Inner));
	TestTrue(TEXT("The payload's Inner is the subobject's nested struct"), InnerField != nullptr && InnerField->Struct == InnerType);
	TestTrue(TEXT("The subobject's nested struct holds Weight and no Inner"), InnerType->FindPropertyByName(Weight) != nullptr && InnerType->FindPropertyByName(Inner) == nullptr);
	return true;
}

/**
 * Record rules unregistered (Rules::UnregisterComponentRecordRules) stop applying, and the types made from them are dropped. Shown with rules
 * registered for UEntityMetaDataTestFastTank that record Speed, a class with no rules outside a test.
 *
 * Unregistered while entity metadata is in use (FMetaDataUseScope), the rules stay until the scope ends: FindComponentRecordRulesClass still finds
 * them, the factory it handed out before the unregistration still makes the rules, and neither the revision nor the generated structs change.
 * Once the scope ends, no rules apply to the class, the revision has moved on and the generated structs were dropped once. Unregistering the
 * same handle again, or an invalid handle, changes nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsUnregisterRecordRulesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.UnregisterRecordRules", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsUnregisterRecordRulesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const UClass& FastTankClass = *UEntityMetaDataTestFastTank::StaticClass();
	const UObject& FastTankDefaults = *FastTankClass.GetDefaultObject();
	const FName Speed = GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestTank, Speed);
	const FProperty* SpeedProperty = FastTankClass.FindPropertyByName(Speed);
	UTEST_NOT_NULL("UEntityMetaDataTestFastTank's Speed", SpeedProperty);
	UTEST_NULL("UEntityMetaDataTestFastTank has no rules outside a test", Rules::FindComponentRecordRulesClass(FastTankClass));

	const uint32 RevisionBeforeInvalid = Rules::GetComponentRecordRulesRevision();
	Rules::UnregisterComponentRecordRules(Rules::FComponentRecordRulesHandle());
	TestEqual(TEXT("Unregistering an invalid handle leaves the revision"), Rules::GetComponentRecordRulesRevision(), RevisionBeforeInvalid);

	const Rules::FComponentRecordRulesHandle Handle = Rules::RegisterComponentRecordRules([]() -> const UClass* { return UEntityMetaDataTestFastTank::StaticClass(); }, [Speed](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [Speed](const UObject&, const FProperty& Property) { return Property.GetFName() == Speed; };
		return RecordRules;
	});
	// Whatever a check below finds, the rules do not outlive the test (a second unregistration changes nothing)
	ON_SCOPE_EXIT
	{
		Rules::UnregisterComponentRecordRules(Handle);
	};
	UTEST_TRUE("The registration's handle is valid", Handle.IsValid());
	TestTrue(TEXT("The registration moves the revision on"), Rules::GetComponentRecordRulesRevision() != RevisionBeforeInvalid);
	TestTrue(TEXT("The rules apply to the class"), Rules::FindComponentRecordRulesClass(FastTankClass) == &FastTankClass);
	const FEntityMetaDataComponentHeader EmptyHeader;
	const UScriptStruct* Payload = GetPayloadStruct(FastTankClass, EmptyHeader);
	UTEST_TRUE("The class's payload struct holds Speed", Payload != nullptr && Payload->FindPropertyByName(Speed) != nullptr);

	const int32 TypesGenerationBefore = Generated::GetGeneratedStructsGeneration();
	const uint32 RevisionBeforeUnregister = Rules::GetComponentRecordRulesRevision();
	{
		const FMetaDataUseScope Scope;
		const Rules::FComponentRecordRulesFactory* MakeRules = nullptr;
		Rules::FindComponentRecordRulesClass(FastTankClass, &MakeRules);
		UTEST_NOT_NULL("In a scope: the class's rules factory", MakeRules);
		Rules::UnregisterComponentRecordRules(Handle);
		TestTrue(TEXT("In a scope: the rules still apply"), Rules::FindComponentRecordRulesClass(FastTankClass) == &FastTankClass);
		const Rules::FComponentRecordRules Made = (*MakeRules)(FastTankDefaults);
		TestTrue(TEXT("In a scope: the factory handed out before the unregistration still makes the rules"), Made.ShouldRecord && Made.ShouldRecord(FastTankDefaults, *SpeedProperty));
		TestEqual(TEXT("In a scope: the revision stays"), Rules::GetComponentRecordRulesRevision(), RevisionBeforeUnregister);
		TestEqual(TEXT("In a scope: the generated structs stay"), Generated::GetGeneratedStructsGeneration(), TypesGenerationBefore);
	}
	TestNull(TEXT("Closed: no rules apply to the class"), Rules::FindComponentRecordRulesClass(FastTankClass));
	TestTrue(TEXT("Closed: the revision moved on"), Rules::GetComponentRecordRulesRevision() != RevisionBeforeUnregister);
	TestEqual(TEXT("Closed: the generated structs were dropped once"), Generated::GetGeneratedStructsGeneration(), TypesGenerationBefore + 1);

	const uint32 RevisionAfter = Rules::GetComponentRecordRulesRevision();
	const int32 TypesGenerationAfter = Generated::GetGeneratedStructsGeneration();
	Rules::UnregisterComponentRecordRules(Handle);
	TestEqual(TEXT("Unregistering the same handle again leaves the revision"), Rules::GetComponentRecordRulesRevision(), RevisionAfter);
	TestEqual(TEXT("Unregistering the same handle again leaves the generated structs"), Generated::GetGeneratedStructsGeneration(), TypesGenerationAfter);
	return true;
}

/**
 * Record rules registered while entity metadata is in use (FMetaDataUseScope) wait until the scope ends, as an unregistration does: a reader
 * in progress sees one set of rules. Shown with rules registered for UEntityMetaDataTestFastTank that record Speed, a class with no rules
 * outside a test.
 *
 * Registered in a scope: the handle is valid at once, but FindComponentRecordRulesClass does not find the rules and the revision stays, until
 * the scope ends; then the rules apply and the revision has moved on. Registered and unregistered in one scope: the unregistration waits
 * behind the registration (deferred work runs in order), so once the scope ends no rules apply, and the revision moved on twice.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsRegisterRecordRulesInUseTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.RegisterRecordRulesInUse", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsRegisterRecordRulesInUseTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;

	const UClass& FastTankClass = *UEntityMetaDataTestFastTank::StaticClass();
	const FName Speed = GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestTank, Speed);
	UTEST_NULL("UEntityMetaDataTestFastTank has no rules outside a test", Rules::FindComponentRecordRulesClass(FastTankClass));
	auto GetFastTankClass = []() -> const UClass* { return UEntityMetaDataTestFastTank::StaticClass(); };
	auto MakeSpeedRules = [Speed](const UObject&)
	{
		Rules::FComponentRecordRules RecordRules;
		RecordRules.ShouldRecord = [Speed](const UObject&, const FProperty& Property) { return Property.GetFName() == Speed; };
		return RecordRules;
	};

	// Registered in a scope. Whatever a check below finds, the rules do not outlive the test (unregistering an invalid handle changes nothing)
	Rules::FComponentRecordRulesHandle Handle;
	ON_SCOPE_EXIT
	{
		Rules::UnregisterComponentRecordRules(Handle);
	};
	const uint32 RevisionBeforeRegister = Rules::GetComponentRecordRulesRevision();
	const int32 TypesGenerationBeforeRegister = Generated::GetGeneratedStructsGeneration();
	{
		const FMetaDataUseScope Scope;
		Handle = Rules::RegisterComponentRecordRules(GetFastTankClass, MakeSpeedRules);
		TestTrue(TEXT("In a scope: the registration's handle is valid at once"), Handle.IsValid());
		TestNull(TEXT("In a scope: the rules registered do not apply yet"), Rules::FindComponentRecordRulesClass(FastTankClass));
		TestEqual(TEXT("In a scope: the revision stays"), Rules::GetComponentRecordRulesRevision(), RevisionBeforeRegister);
		TestEqual(TEXT("In a scope: the generated structs stay"), Generated::GetGeneratedStructsGeneration(), TypesGenerationBeforeRegister);
	}
	TestTrue(TEXT("Closed: the rules apply to the class"), Rules::FindComponentRecordRulesClass(FastTankClass) == &FastTankClass);
	TestTrue(TEXT("Closed: the revision moved on"), Rules::GetComponentRecordRulesRevision() != RevisionBeforeRegister);
	Rules::UnregisterComponentRecordRules(Handle);
	Handle = Rules::FComponentRecordRulesHandle();
	UTEST_NULL("Unregistered outside a scope: no rules apply to the class", Rules::FindComponentRecordRulesClass(FastTankClass));

	// Registered and unregistered in one scope
	const uint32 RevisionBeforePair = Rules::GetComponentRecordRulesRevision();
	{
		const FMetaDataUseScope Scope;
		const Rules::FComponentRecordRulesHandle PairHandle = Rules::RegisterComponentRecordRules(GetFastTankClass, MakeSpeedRules);
		TestTrue(TEXT("Registered and unregistered in one scope: the handle is valid"), PairHandle.IsValid());
		Rules::UnregisterComponentRecordRules(PairHandle);
		TestNull(TEXT("Registered and unregistered in one scope: no rules apply in the scope"), Rules::FindComponentRecordRulesClass(FastTankClass));
		TestEqual(TEXT("Registered and unregistered in one scope: the revision stays in the scope"), Rules::GetComponentRecordRulesRevision(), RevisionBeforePair);
	}
	TestNull(TEXT("Registered and unregistered in one scope, closed: the rules are gone"), Rules::FindComponentRecordRulesClass(FastTankClass));
	TestEqual(TEXT("Registered and unregistered in one scope, closed: the revision moved on once per change"), Rules::GetComponentRecordRulesRevision(), RevisionBeforePair + 2u);
	return true;
}

/**
 * Rules::FindPropertyByVerseName tells apart Verse names that differ only by case: a Verse name is case sensitive (a class may declare both
 * Color and color, reflected under two mangled names), while FName's == and its map hash ignore case.
 *
 * Shown on a class built for the test, with four int properties:
 *   - the mangled names of the Verse fields Color and color (Verse::Names::VersePropToUEFName: "__verse_0x" + the name's CRC + "_" + the
 *     name; the CRCs differ, so do the property names);
 *   - Size and size, two properties declared under their own names (as C++ declares them), which FindPropertyByName does not tell apart.
 * Each Verse name finds its own property, on a first lookup (resolved) and on a second one (cached), whichever of the two casings is looked
 * up first.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataRecordRulesVerseNameCaseTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Rules.FindPropertyByVerseNameIsCaseSensitive", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataRecordRulesVerseNameCaseTest::RunTest(const FString& Parameters)
{
	const FName UpperColor(TEXT("Color"));
	const FName LowerColor(TEXT("color"));
	const FName UpperSize(TEXT("Size"));
	const FName LowerSize(TEXT("size"));
	UTEST_TRUE("The two Color names differ by case only", UpperColor == LowerColor && !UpperColor.IsEqual(LowerColor, ENameCase::CaseSensitive));
	UTEST_TRUE("The two Size names differ by case only", UpperSize == LowerSize && !UpperSize.IsEqual(LowerSize, ENameCase::CaseSensitive));
	const FName UpperColorMangled = ::Verse::Names::VersePropToUEFName(TEXT("Color"));
	const FName LowerColorMangled = ::Verse::Names::VersePropToUEFName(TEXT("color"));
	UTEST_TRUE("Color and color are mangled into two different property names", UpperColorMangled != LowerColorMangled);
	UTEST_TRUE("The mangled names decode to Color and color", ::Verse::Names::UEPropToVerseFName(UpperColorMangled).IsEqual(UpperColor, ENameCase::CaseSensitive) && ::Verse::Names::UEPropToVerseFName(LowerColorMangled).IsEqual(LowerColor, ENameCase::CaseSensitive));

	UPackage* Package = GetTransientPackage();
	UClass* Class = NewObject<UClass>(Package, MakeUniqueObjectName(Package, UClass::StaticClass(), TEXT("EntityMetaDataTestVerseNameCase")), RF_Public | RF_Transient);
	ON_SCOPE_EXIT
	{
		Class->MarkAsGarbage();
	};
	Class->SetSuperStruct(UObject::StaticClass());
	FIntProperty* UpperColorProperty = new FIntProperty(Class, UpperColorMangled);
	FIntProperty* LowerColorProperty = new FIntProperty(Class, LowerColorMangled);
	FIntProperty* UpperSizeProperty = new FIntProperty(Class, UpperSize);
	FIntProperty* LowerSizeProperty = new FIntProperty(Class, LowerSize);
	for (FIntProperty* Property : { UpperColorProperty, LowerColorProperty, UpperSizeProperty, LowerSizeProperty })
	{
		Class->AddCppProperty(Property);
	}
	Class->Bind();
	Class->StaticLink(/*bRelinkExistingProperties*/ true);
	Class->AssembleReferenceTokenStream();
	UTEST_TRUE("The plain properties keep their casings", UpperSizeProperty->GetFName().IsEqual(UpperSize, ENameCase::CaseSensitive) && LowerSizeProperty->GetFName().IsEqual(LowerSize, ENameCase::CaseSensitive));

	// Color looked up before color, size before Size: a case-insensitive cache answers the second casing with the first one's property
	struct FLookup
	{
		FName VerseName;
		const FProperty* Expected;
	};
	const FLookup Lookups[] =
	{
		{ UpperColor, UpperColorProperty },
		{ LowerColor, LowerColorProperty },
		{ LowerSize, LowerSizeProperty },
		{ UpperSize, UpperSizeProperty },
	};
	for (const TCHAR* Pass : { TEXT("first lookup"), TEXT("cached lookup") })
	{
		for (const FLookup& Lookup : Lookups)
		{
			const FProperty* Found = UE::EntityMetaData::Rules::FindPropertyByVerseName(*Class, Lookup.VerseName);
			TestTrue(*FString::Printf(TEXT("%s, %s: its own property (found %s)"), Pass, *Lookup.VerseName.ToString(), Found != nullptr ? *Found->GetName() : TEXT("none")), Found == Lookup.Expected);
		}
	}
	return true;
}

/**
 * What a record can hold (CanHoldProperty), the one rule of the type builder and of the validations: a map yes, a hard reference to an object
 * that is not a subobject no, a struct holding an object reference no, a subobject field yes, a soft object reference yes; and the payload
 * type made for the same properties has a field for exactly the ones held.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsCanHoldPropertyTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.CanHoldProperty", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsCanHoldPropertyTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const UClass& CasesClass = *UEntityMetaDataTestHoldCases::StaticClass();
	const TPair<FName, bool> Cases[] = {
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestHoldCases, Loot), true },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestHoldCases, Owner), false },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestHoldCases, Spawn), false },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestHoldCases, Anchor), true },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestHoldCases, Asset), true },
	};
	for (const TPair<FName, bool>& Case : Cases)
	{
		const FProperty* Property = CasesClass.FindPropertyByName(Case.Key);
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s exists"), *Case.Key.ToString()), Property);
		TestEqual(*FString::Printf(TEXT("A record can hold %s: %s"), *Case.Key.ToString(), Case.Value ? TEXT("yes") : TEXT("no")), CanHoldProperty(CasesClass, *Property), Case.Value);
	}

	// The type builder agrees: a field for each property held, the subobject field a struct for the subobject the header names
	const FScopedTestRules Rules(CasesClass);
	AddExpectedMessage(TEXT("it holds or serializes object references"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1, false);
	FEntityMetaDataComponentHeader Header;
	AddHeaderEntry(TEXT("Anchor"), *UEntityMetaDataTestPoint::StaticClass(), TEXT("Anchor"), Header);
	const UScriptStruct* Payload = GetPayloadStruct(CasesClass, Header);
	UTEST_NOT_NULL("The payload struct was generated", Payload);
	for (const TPair<FName, bool>& Case : Cases)
	{
		TestEqual(*FString::Printf(TEXT("The payload struct has a field for %s exactly when a record can hold it"), *Case.Key.ToString()), Payload->FindPropertyByName(Case.Key) != nullptr, Case.Value);
	}
	return true;
}

/**
 * What a record can hold counts what a property's type serializes, not only its reflected fields (FProperty::ContainsObjectReference): an
 * instanced struct, a field path, a delegate and soft pointers inside a container are not held; a double, a bool, an int64, a color, a
 * transform and the transform component's local transform (a Verse transform) are. A walk over the reflected fields alone would read the
 * instanced struct, the field path and the delegate as held.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsSerializedReferencesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.SerializedReferences", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsSerializedReferencesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const UClass& CasesClass = *UEntityMetaDataTestReferenceCases::StaticClass();
	const TPair<FName, bool> Cases[] = {
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestReferenceCases, Bag), false },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestReferenceCases, Field), false },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestReferenceCases, Ping), false },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestReferenceCases, Assets), false },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestReferenceCases, Speed), true },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestReferenceCases, bLit), true },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestReferenceCases, Count), true },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestReferenceCases, Tint), true },
		{ GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestReferenceCases, Offset), true },
	};
	for (const TPair<FName, bool>& Case : Cases)
	{
		const FProperty* Property = CasesClass.FindPropertyByName(Case.Key);
		UTEST_NOT_NULL(*FString::Printf(TEXT("%s exists"), *Case.Key.ToString()), Property);
		TestEqual(*FString::Printf(TEXT("A record can hold %s: %s"), *Case.Key.ToString(), Case.Value ? TEXT("yes") : TEXT("no")), CanHoldProperty(CasesClass, *Property), Case.Value);
	}

	const UClass& TransformClass = *verse::transform_component::StaticClass();
	const FProperty* LocalTransform = UE::EntityMetaData::Rules::FindPropertyByVerseName(TransformClass, TEXT("LocalTransformInternal"));
	UTEST_NOT_NULL("The transform component's local transform", LocalTransform);
	TestTrue(TEXT("A record can hold the transform component's local transform"), CanHoldProperty(TransformClass, *LocalTransform));
	return true;
}

/**
 * The cached AreRecordRulesRefused answers are emptied with the generated structs, with no rules change: a rebuild that replaces a subobject
 * class can change the answer, which is decided from the subobject classes too. Shown with test rules on UEntityMetaDataTestHoldCases
 * recording the class's map Loot: not refused; the rules then also select the class's hard reference Owner, without telling the metadata:
 * the cached answer stays (not refused); once the generated structs are dropped, the rules are refused (a hard reference cannot be held).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsRulesRefusedResetTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.RulesRefusedReset", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsRulesRefusedResetTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const UClass& HoldClass = *UEntityMetaDataTestHoldCases::StaticClass();
	bool bRecordOwner = false;
	const FScopedTestRules Rules(HoldClass, [&bRecordOwner](const FProperty& Property)
	{
		return Property.GetFName() == GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestHoldCases, Loot) || (bRecordOwner && Property.GetFName() == GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestHoldCases, Owner));
	});
	TestFalse(TEXT("Rules recording the map: not refused"), AreRecordRulesRefused(HoldClass));
	// The rules now select the hard reference too, and nothing tells the metadata: what is cached stays
	bRecordOwner = true;
	TestFalse(TEXT("The answer is cached: still not refused"), AreRecordRulesRefused(HoldClass));
	InvalidateGeneratedStructs();
	TestTrue(TEXT("Dropping the generated structs empties the cached answers: refused now"), AreRecordRulesRefused(HoldClass));
	return true;
}

/**
 * The lifetime of the generated structs: created without RF_Standalone, a type survives a garbage collection while it is current (the keeper
 * holds it), and once dropped by an invalidation it is freed by the next collection when no value of it is left.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsLifetimeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.Lifetime", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsLifetimeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const UClass& PointClass = *UEntityMetaDataTestPoint::StaticClass();
	const FScopedTestRules Rules(PointClass);
	const FEntityMetaDataComponentHeader EmptyHeader;
	const UScriptStruct* Type = GetPayloadStruct(PointClass, EmptyHeader);
	UTEST_NOT_NULL("The type was generated", Type);
	TestFalse(TEXT("The type is not standalone: only references keep it"), Type->HasAnyFlags(RF_Standalone));
	const TWeakObjectPtr<const UScriptStruct> Current = Type;

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TestTrue(TEXT("A current type survives a garbage collection"), Current.IsValid());
	TestTrue(TEXT("The cache still gives it"), Current.IsValid() && GetPayloadStruct(PointClass, EmptyHeader) == Current.Get());

	InvalidateGeneratedStructs();
	const TWeakObjectPtr<const UScriptStruct> Next = GetPayloadStruct(PointClass, EmptyHeader);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TestFalse(TEXT("A dropped type no value uses is freed by the next collection"), Current.IsValid());
	TestTrue(TEXT("The type made since survives"), Next.IsValid());
	return true;
}

/**
 * The lifetime of the generated structs' packages: no package is rooted, each lives while a generated struct in it does.
 *
 * Steps:
 *   1. Two layouts of UEntityMetaDataTestArrayHolder are made. Kept: Details[D0], a UEntityMetaDataTestDetail. Dropped: the same Details[D0],
 *      holding Layers[L0], a UEntityMetaDataTestLayer. Their payload structs go in the shared package (GetGeneratedStructsPackage); each
 *      nested struct goes in its own layout package.
 *   2. A value of Kept's payload struct is held and its type reported to the garbage collector, as an entity metadata store reports the
 *      types of its values (FEntityMetaDataStore::AddReferencedObjects).
 *   3. The generated structs are dropped (InvalidateGeneratedStructs), then a full garbage collection runs.
 *   4. The same layouts are made again.
 *
 * Results:
 *   - After step 3, Dropped's types and their layout packages, empty now, are freed.
 *   - Kept's payload struct survives (the held value uses it), and so does its nested struct (a field of the payload struct holds it).
 *   - The shared package and Kept's layout package survive: each still holds a struct in use.
 *   - After step 4, Dropped's layout packages are made again under the same names, and the new types hold the same fields.
 *   - Kept's new nested struct goes in the layout package that survived, next to the dropped one the held value still uses.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsPackageLifetimeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.PackageLifetime", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsPackageLifetimeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const UClass& HolderClass = *UEntityMetaDataTestArrayHolder::StaticClass();
	const FScopedTestRules Rules(HolderClass);
	const FName DetailPath(TEXT("Details[D0]"));
	const FEntityMetaDataRecordPath DetailRecordPath = TextPath(TEXT("Details[D0]"));
	const FEntityMetaDataRecordPath LayerPath = TextPath(TEXT("Details[D0].Layers[L0]"));
	FEntityMetaDataComponentHeader KeptHeader;
	AddHeaderEntry(TEXT("Details[D0]"), *UEntityMetaDataTestDetail::StaticClass(), TEXT("D0"), KeptHeader);
	FEntityMetaDataComponentHeader DroppedHeader = KeptHeader;
	AddHeaderEntry(TEXT("Details[D0].Layers[L0]"), *UEntityMetaDataTestLayer::StaticClass(), TEXT("L0"), DroppedHeader);

	// No type made by an earlier test is left: the types and packages checked below are only this test's
	InvalidateGeneratedStructs();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	const UScriptStruct* KeptPayload = GetPayloadStruct(HolderClass, KeptHeader);
	const UScriptStruct* KeptDetail = GetGeneratedStruct(HolderClass, KeptHeader, DetailRecordPath);
	const UScriptStruct* DroppedPayload = GetPayloadStruct(HolderClass, DroppedHeader);
	const UScriptStruct* DroppedDetail = GetGeneratedStruct(HolderClass, DroppedHeader, DetailRecordPath);
	const UScriptStruct* DroppedLayer = GetGeneratedStruct(HolderClass, DroppedHeader, LayerPath);
	UTEST_NOT_NULL("The kept payload struct was made", KeptPayload);
	UTEST_NOT_NULL("The kept detail struct was made", KeptDetail);
	UTEST_NOT_NULL("The dropped payload struct was made", DroppedPayload);
	UTEST_NOT_NULL("The dropped detail struct was made", DroppedDetail);
	UTEST_NOT_NULL("The dropped layer struct was made", DroppedLayer);
	UPackage* SharedPackage = GetGeneratedStructsPackage();
	TestTrue(TEXT("The payload structs are in the shared package, each nested struct in a layout package of its own"), KeptPayload->GetPackage() == SharedPackage && DroppedPayload->GetPackage() == SharedPackage && KeptDetail->GetPackage() != SharedPackage && KeptDetail->GetPackage() != DroppedDetail->GetPackage() && DroppedDetail->GetPackage() != DroppedLayer->GetPackage());
	TestFalse(TEXT("No package is rooted"), SharedPackage->IsRooted() || KeptDetail->GetPackage()->IsRooted() || DroppedDetail->GetPackage()->IsRooted() || DroppedLayer->GetPackage()->IsRooted());

	// Kept's payload value, its type reported to the garbage collector as a store reports the types of its values
	struct FValueHolder : public FGCObject
	{
		FInstancedStruct Value;

		virtual void AddReferencedObjects(FReferenceCollector& InCollector) override
		{
			TObjectPtr<const UScriptStruct> Type = Value.GetScriptStruct();
			InCollector.AddReferencedObject(Type);
		}

		virtual FString GetReferencerName() const override
		{
			return TEXT("FEntityMetaDataGeneratedStructsPackageLifetimeTest::FValueHolder");
		}
	};
	FValueHolder Held;
	Held.Value.InitializeAs(KeptPayload);

	const TWeakObjectPtr<const UScriptStruct> WeakKeptPayload = KeptPayload;
	const TWeakObjectPtr<const UScriptStruct> WeakKeptDetail = KeptDetail;
	const TWeakObjectPtr<const UScriptStruct> WeakDroppedPayload = DroppedPayload;
	const TWeakObjectPtr<const UScriptStruct> WeakDroppedDetail = DroppedDetail;
	const TWeakObjectPtr<const UScriptStruct> WeakDroppedLayer = DroppedLayer;
	const TWeakObjectPtr<UPackage> WeakSharedPackage = SharedPackage;
	const TWeakObjectPtr<UPackage> WeakKeptPackage = KeptDetail->GetPackage();
	const TWeakObjectPtr<UPackage> WeakDroppedDetailPackage = DroppedDetail->GetPackage();
	const TWeakObjectPtr<UPackage> WeakDroppedLayerPackage = DroppedLayer->GetPackage();
	const FString DroppedDetailPackageName = DroppedDetail->GetPackage()->GetName();
	const FString DroppedLayerPackageName = DroppedLayer->GetPackage()->GetName();

	InvalidateGeneratedStructs();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	TestFalse(TEXT("The dropped types no value uses are freed"), WeakDroppedPayload.IsValid() || WeakDroppedDetail.IsValid() || WeakDroppedLayer.IsValid());
	TestFalse(TEXT("Their layout packages, empty now, are freed"), WeakDroppedDetailPackage.IsValid() || WeakDroppedLayerPackage.IsValid());
	TestTrue(TEXT("Their layout packages are not found by name either"), FindObject<UPackage>(nullptr, *DroppedDetailPackageName) == nullptr && FindObject<UPackage>(nullptr, *DroppedLayerPackageName) == nullptr);
	TestTrue(TEXT("The payload struct of the held value survives"), WeakKeptPayload.IsValid() && Held.Value.GetScriptStruct() == WeakKeptPayload.Get());
	TestTrue(TEXT("Its nested struct survives: a field of the payload struct holds it"), WeakKeptDetail.IsValid());
	TestTrue(TEXT("The shared package survives, with the payload struct in it"), WeakSharedPackage.IsValid() && WeakKeptPayload.IsValid() && WeakKeptPayload->GetPackage() == WeakSharedPackage.Get());
	TestTrue(TEXT("Kept's layout package survives, with the nested struct in it"), WeakKeptPackage.IsValid() && WeakKeptDetail.IsValid() && WeakKeptDetail->GetPackage() == WeakKeptPackage.Get());

	// The same layouts again
	const UScriptStruct* NewDroppedPayload = GetPayloadStruct(HolderClass, DroppedHeader);
	const UScriptStruct* NewDroppedDetail = GetGeneratedStruct(HolderClass, DroppedHeader, DetailRecordPath);
	const UScriptStruct* NewDroppedLayer = GetGeneratedStruct(HolderClass, DroppedHeader, LayerPath);
	UTEST_NOT_NULL("The dropped layout's payload struct is made again", NewDroppedPayload);
	UTEST_NOT_NULL("The dropped layout's detail struct is made again", NewDroppedDetail);
	UTEST_NOT_NULL("The dropped layout's layer struct is made again", NewDroppedLayer);
	TestTrue(TEXT("Its layout packages are made again, under the same names"), NewDroppedDetail->GetPackage()->GetName() == DroppedDetailPackageName && NewDroppedLayer->GetPackage()->GetName() == DroppedLayerPackageName);
	TestTrue(TEXT("The new nested structs are generated structs with the nested struct name"), IsGeneratedStruct(*NewDroppedDetail) && IsGeneratedStruct(*NewDroppedLayer) && NewDroppedDetail->GetFName() == GetNestedStructName() && NewDroppedLayer->GetFName() == GetNestedStructName());
	const FStructProperty* DetailField = CastField<FStructProperty>(NewDroppedPayload->FindPropertyByName(DetailPath));
	const FStructProperty* LayerField = CastField<FStructProperty>(NewDroppedDetail->FindPropertyByName(TEXT("Layers[L0]")));
	TestTrue(TEXT("The new payload struct's element field is the new detail struct"), DetailField != nullptr && DetailField->Struct == NewDroppedDetail);
	TestTrue(TEXT("The new detail struct's element field is the new layer struct"), LayerField != nullptr && LayerField->Struct == NewDroppedLayer);
	FInstancedStruct NewValue;
	NewValue.InitializeAs(NewDroppedPayload);
	TestTrue(TEXT("A value of the new payload struct is made"), NewValue.IsValid() && NewValue.GetScriptStruct() == NewDroppedPayload);

	const UScriptStruct* NewKeptDetail = GetGeneratedStruct(HolderClass, KeptHeader, DetailRecordPath);
	TestTrue(TEXT("Kept's nested struct made again goes in the layout package that survived, next to the dropped one still in use"), NewKeptDetail != nullptr && WeakKeptDetail.IsValid() && NewKeptDetail != WeakKeptDetail.Get() && NewKeptDetail->GetPackage() == WeakKeptPackage.Get());
	return true;
}

/**
 * A level's values-only entries (Modified, saved for the objects the parent level held then) resolve the same whatever order its header
 * lists them in: an owner's entry is resolved before the entries under it, as a nested entry finds its stand-in under its owner's entry,
 * which the owner's own stand-in may rename.
 *
 * Built by hand on entity_metadata_nested_holder_component (the VerseContent plugin's nested subobject test types), whose subobject field
 * Detail holds an entity_metadata_nested_detail whose subobject field Noise holds an entity_metadata_nested_noise:
 * - the level H saves values only for Detail and Detail.Noise, named as the class defaults name them (its package exports both objects);
 * - its parent level has since replaced Detail with an object named StandInsOwnersFirst_Detail, holding a Noise named
 *   StandInsOwnersFirst_Noise;
 * - H is decoded over that parent level twice: once with the parent's header listing Detail before Detail.Noise, once listing Detail.Noise
 *   first (the decoded header keeps the parent's order, so H's entries come child first).
 * Expected: both decodes give the same entries; Detail resolves to the parent's StandInsOwnersFirst_Detail, and Detail.Noise to the parent's
 * StandInsOwnersFirst_Noise under it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsStandInsOwnersFirstTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.StandInsOwnersFirst", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsStandInsOwnersFirstTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Generated;

	auto FindClass = [](const TCHAR* Name) -> UClass*
	{
		return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(Name);
	};
	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, TEXT("VerseContent"), TEXT("the nested subobject test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UClass* HolderClass = FindClass(TEXT("entity_metadata_nested_holder_component"));
	UClass* DetailClass = FindClass(TEXT("entity_metadata_nested_detail"));
	UClass* NoiseClass = FindClass(TEXT("entity_metadata_nested_noise"));
	UTEST_NOT_NULL("The nested subobject test type entity_metadata_nested_holder_component of the VerseContent plugin", HolderClass);
	UTEST_NOT_NULL("The nested subobject test type entity_metadata_nested_detail of the VerseContent plugin", DetailClass);
	UTEST_NOT_NULL("The nested subobject test type entity_metadata_nested_noise of the VerseContent plugin", NoiseClass);
	// The holder records every editable field of the test types, at every depth, as the NestedSubObjects test's rules do (registered for
	// this test only, when the holder has no rules yet; the same rules whichever test registers them)
	UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules HolderRules;
	if (UE::EntityMetaData::Rules::FindComponentRecordRulesClass(*HolderClass) == nullptr)
	{
		HolderRules = UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules([FindClass]() -> const UClass* { return FindClass(TEXT("entity_metadata_nested_holder_component")); }, [](const UObject&)
		{
			UE::EntityMetaData::Rules::FComponentRecordRules RecordRules;
			RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return Property.HasAnyPropertyFlags(CPF_Edit) && Property.GetOwnerClass() != nullptr && Property.GetOwnerClass()->GetName().Contains(TEXT("entity_metadata_nested_")); };
			return RecordRules;
		});
		UE::EntityMetaData::Tests::Hooks::NotifyComponentRecordRulesChanged();
	}
	auto FindField = [](const UClass& Class, const TCHAR* VerseName) -> const FProperty*
	{
		for (TFieldIterator<FProperty> It(&Class); It; ++It)
		{
			if (::Verse::Names::UEPropToVerseFName(It->GetFName()) == FName(VerseName))
			{
				return *It;
			}
		}
		return nullptr;
	};
	const FProperty* DetailField = FindField(*HolderClass, TEXT("Detail"));
	const FProperty* NoiseField = FindField(*DetailClass, TEXT("Noise"));
	UTEST_NOT_NULL("The test types have their fields: Detail", DetailField);
	UTEST_NOT_NULL("The test types have their fields: Noise", NoiseField);
	const FEntityMetaDataRecordPath DetailPath = UE::EntityMetaData::Tests::GeneratedStructs::FieldPath(DetailField->GetFName());
	const FEntityMetaDataRecordPath NoisePath = DetailPath.Join(NoiseField->GetFName());

	Record::FComponentLevel Defaults;
	UTEST_TRUE("The holder's class defaults level", Record::MakeDefaultsLevel(*HolderClass, Defaults) && Defaults.Header.IsSet());
	const FEntityMetaDataComponentHeader& DefaultsHeader = Defaults.Header.GetValue();
	UTEST_TRUE("The class defaults hold Detail and Detail.Noise", DefaultsHeader.SubObjects.Contains(DetailPath) && DefaultsHeader.SubObjects.Contains(NoisePath));
	const TArray<FName> OldDetailObjectPath = DefaultsHeader.SubObjects[DetailPath].SubObjectNameChain;
	const TArray<FName> OldNoiseObjectPath = DefaultsHeader.SubObjects[NoisePath].SubObjectNameChain;
	UTEST_TRUE("The class defaults' Detail.Noise is under their Detail", OldDetailObjectPath.Num() == 1 && OldNoiseObjectPath.Num() == 2 && OldNoiseObjectPath[0] == OldDetailObjectPath[0]);

	// The level H: values only for Detail and Detail.Noise (Modified entries), saved over the class defaults, whose objects its package exports
	const FName ComponentName(TEXT("H"));
	Record::FComponentLevel Level = Defaults;
	FEntityMetaDataComponentHeader& LevelHeader = Level.Header.GetValue();
	LevelHeader.SubObjects[DetailPath].bValuesOnly = true;
	LevelHeader.SubObjects[NoisePath].bValuesOnly = true;
	auto SetModified = [](const FEntityMetaDataRecordPath& InSubObjectPropertyPath, FOverriddenPropertySet& InOutOverrides)
	{
		const FMapProperty* MapProperty = CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentHeader, SubObjects)));
		FOverriddenPropertyNode& Root = InOutOverrides.GetRootOverriddenPropertyNode();
		if (Root.GetOperation() == EOverriddenPropertyOperation::None)
		{
			Root.SetOperation(EOverriddenPropertyOperation::Modified);
		}
		const FOverriddenPropertyNodeID MapID(MapProperty);
		FOverriddenPropertyNode* MapNode = Root.FindNode(MapID);
		if (MapNode == nullptr)
		{
			MapNode = InOutOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, Root, MapID);
		}
		InOutOverrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, *MapNode, FOverriddenPropertyNodeID::FromMapKey(MapProperty->KeyProp, &InSubObjectPropertyPath));
	};
	SetModified(DetailPath, Level.HeaderOverrides);
	SetModified(NoisePath, Level.HeaderOverrides);
	UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables RecordTables;
	TArray<uint8> HeaderBytes;
	TArray<uint8> PayloadBytes;
	UTEST_TRUE("The level was written over the class defaults", UE::EntityMetaData::Tests::GeneratedUtils::EncodeComponentLevelBytes(*HolderClass, Defaults, Level, RecordTables.Tables, HeaderBytes, PayloadBytes));
	FEntityMetaDataExportClasses ExportClasses;
	ExportClasses.ClassesByExportKey.Add(FEntityMetaDataExportClasses::MakeExportKey({ ComponentName }), FSoftClassPath(HolderClass));
	ExportClasses.ClassesByExportKey.Add(FEntityMetaDataExportClasses::MakeExportKey({ ComponentName, OldDetailObjectPath[0] }), FSoftClassPath(DetailClass));
	ExportClasses.ClassesByExportKey.Add(FEntityMetaDataExportClasses::MakeExportKey({ ComponentName, OldNoiseObjectPath[0], OldNoiseObjectPath[1] }), FSoftClassPath(NoiseClass));

	// The parent level since: Detail replaced by an object of another name, holding a Noise of another name
	const FName NewDetailName(TEXT("StandInsOwnersFirst_Detail"));
	const FName NewNoiseName(TEXT("StandInsOwnersFirst_Noise"));
	Record::FComponentLevel OwnerFirstParent = Defaults;
	{
		FEntityMetaDataComponentHeader& Header = OwnerFirstParent.Header.GetValue();
		Header.SubObjects[DetailPath].SubObjectName = NewDetailName;
		Header.SubObjects[DetailPath].SubObjectNameChain = { NewDetailName };
		Header.SubObjects[NoisePath].SubObjectName = NewNoiseName;
		Header.SubObjects[NoisePath].SubObjectNameChain = { NewDetailName, NewNoiseName };
	}
	// The same parent level, its header listing every entry in the other order: Detail.Noise before Detail
	auto ReorderedParent = [&OwnerFirstParent](bool bChildFirst)
	{
		Record::FComponentLevel Reordered = OwnerFirstParent;
		FEntityMetaDataComponentHeader& Header = Reordered.Header.GetValue();
		const FEntityMetaDataComponentHeader& Source = OwnerFirstParent.Header.GetValue();
		TArray<FEntityMetaDataRecordPath> Keys;
		Source.SubObjects.GetKeys(Keys);
		Keys.Sort([bChildFirst](const FEntityMetaDataRecordPath& A, const FEntityMetaDataRecordPath& B) { return bChildFirst ? A.Num() > B.Num() : A.Num() < B.Num(); });
		Header.SubObjects.Reset();
		for (const FEntityMetaDataRecordPath& Key : Keys)
		{
			Header.SubObjects.Add(Key, Source.SubObjects[Key]);
		}
		return Reordered;
	};
	auto IndexOf = [](const FEntityMetaDataComponentHeader& InHeader, const FEntityMetaDataRecordPath& InSubObjectPropertyPath) -> int32
	{
		int32 Index = 0;
		for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : InHeader.SubObjects)
		{
			if (Pair.Key == InSubObjectPropertyPath)
			{
				return Index;
			}
			++Index;
		}
		return INDEX_NONE;
	};

	Record::FComponentLevel OwnerFirst;
	Record::FComponentLevel ChildFirst;
	const Record::FComponentLevel OwnerFirstParentSorted = ReorderedParent(/*bChildFirst*/ false);
	const Record::FComponentLevel ChildFirstParent = ReorderedParent(/*bChildFirst*/ true);
	UTEST_TRUE("Owner first: the level resolves", Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, OwnerFirstParentSorted, ExportClasses, ComponentName, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, OwnerFirst) && OwnerFirst.Header.IsSet());
	UTEST_TRUE("Child first: the level resolves", Record::DecodeComponentLevel(*HolderClass, HeaderBytes, PayloadBytes, ChildFirstParent, ExportClasses, ComponentName, Record::EInheritedSubObjectClasses::FromParentLevel, RecordTables.Tables, ChildFirst) && ChildFirst.Header.IsSet());
	const FEntityMetaDataComponentHeader& OwnerFirstHeader = OwnerFirst.Header.GetValue();
	const FEntityMetaDataComponentHeader& ChildFirstHeader = ChildFirst.Header.GetValue();

	// The scenario: the decoded headers list the level's two entries in both orders
	TestTrue(TEXT("Scenario: owner first, the decoded header lists Detail before Detail.Noise"), IndexOf(OwnerFirstHeader, DetailPath) != INDEX_NONE && IndexOf(OwnerFirstHeader, DetailPath) < IndexOf(OwnerFirstHeader, NoisePath));
	TestTrue(TEXT("Scenario: child first, the decoded header lists Detail.Noise before Detail"), IndexOf(ChildFirstHeader, NoisePath) != INDEX_NONE && IndexOf(ChildFirstHeader, NoisePath) < IndexOf(ChildFirstHeader, DetailPath));

	// The owner first: Detail resolves to the parent's object, and Detail.Noise to the parent's object under it
	const FEntityMetaDataSavedComponentSubObjectEntry* Detail = OwnerFirstHeader.SubObjects.Find(DetailPath);
	const FEntityMetaDataSavedComponentSubObjectEntry* Noise = OwnerFirstHeader.SubObjects.Find(NoisePath);
	UTEST_NOT_NULL("Owner first: the Detail entry is kept", Detail);
	UTEST_NOT_NULL("Owner first: the Detail.Noise entry is kept", Noise);
	TestTrue(*FString::Printf(TEXT("Owner first: Detail resolves to the parent level's object (%s)"), *Detail->SubObjectName.ToString()), Detail->SubObjectName == NewDetailName && Detail->SubObjectNameChain == TArray<FName>({ NewDetailName }));
	TestTrue(*FString::Printf(TEXT("Owner first: Detail.Noise resolves to the parent level's object under it (%s)"), *FString::JoinBy(Noise->SubObjectNameChain, TEXT("."), [](FName Name) { return Name.ToString(); })), Noise->SubObjectName == NewNoiseName && Noise->SubObjectNameChain == TArray<FName>({ NewDetailName, NewNoiseName }));

	// The child first: the same entries, names, object paths and classes
	TestEqual(TEXT("Child first: as many entries"), ChildFirstHeader.SubObjects.Num(), OwnerFirstHeader.SubObjects.Num());
	for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : OwnerFirstHeader.SubObjects)
	{
		const FEntityMetaDataSavedComponentSubObjectEntry* Other = ChildFirstHeader.SubObjects.Find(Pair.Key);
		const FSoftClassPath* Class = OwnerFirstHeader.FindSubObjectClassPath(Pair.Key);
		const FSoftClassPath* OtherClass = ChildFirstHeader.FindSubObjectClassPath(Pair.Key);
		const bool bSame = Other != nullptr && Other->SubObjectName == Pair.Value.SubObjectName && Other->SubObjectNameChain == Pair.Value.SubObjectNameChain && (Class != nullptr) == (OtherClass != nullptr) && (Class == nullptr || *Class == *OtherClass);
		TestTrue(*FString::Printf(TEXT("Child first: '%s' resolves as owner first (%s)"), *Pair.Key.ToString(), Other != nullptr ? *FString::JoinBy(Other->SubObjectNameChain, TEXT("."), [](FName Name) { return Name.ToString(); }) : TEXT("missing")), bSame);
	}
	return true;
}

/**
 * The saved property path hash (HashPropertyPath) is CityHash32 of the lowercased path's UTF-16 bytes, whatever the build's TCHAR width:
 * pinned against the hash of a UTF-16 literal, so a change of encoding shows here before it changes the hashes records save.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsHashPropertyPathTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.HashPropertyPathEncoding", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsHashPropertyPathTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Generated;

	static const char16_t LowerPath[] = u"details[d0].color";
	const uint32 Expected = CityHash32(reinterpret_cast<const char*>(LowerPath), uint32((UE_ARRAY_COUNT(LowerPath) - 1) * sizeof(char16_t)));
	TestTrue(TEXT("The hash of Details[D0].Color is CityHash32 of the UTF-16 bytes of details[d0].color"), HashPropertyPath(TEXT("Details[D0].Color")) == Expected);
	TestTrue(TEXT("The hash ignores case"), HashPropertyPath(TEXT("details[d0].color")) == HashPropertyPath(TEXT("DETAILS[D0].COLOR")));
	TestTrue(TEXT("Two paths hash apart"), HashPropertyPath(TEXT("Details[D0].Color")) != HashPropertyPath(TEXT("Details[D1].Color")));
	return true;
}

/**
 * A readable part of 2000 characters (class names that long) still gives a generated struct name under the FName length limit: the readable
 * part is cut to its first 200 characters, and the hash of the key keeps two keys of the same readable part apart.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsLongReadableNameTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.LongReadableName", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsLongReadableNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Generated;

	const FString Readable = FString::ChrN(2000, TEXT('A'));
	const FString Name = MakeGeneratedStructName(TEXT("V"), Readable, TEXT("/Game/Long.Key"));
	const FString OtherName = MakeGeneratedStructName(TEXT("V"), Readable, TEXT("/Game/Long.OtherKey"));
	TestTrue(*FString::Printf(TEXT("The name stays under the FName length limit (%d characters)"), Name.Len()), Name.Len() < NAME_SIZE);
	TestTrue(TEXT("The name holds the first 200 characters of the readable part, then the hash"), Name.StartsWith(TEXT("EntityMetaData_V_") + FString::ChrN(200, TEXT('A')) + TEXT("_"), ESearchCase::CaseSensitive) && !Name.StartsWith(TEXT("EntityMetaData_V_") + FString::ChrN(201, TEXT('A')), ESearchCase::CaseSensitive));
	TestNotEqual(TEXT("Two keys of the same readable part get two names"), Name, OtherName);
	// Only named when under the limit: a longer text would fail the FName length check
	TestTrue(TEXT("The name makes a valid FName"), Name.Len() < NAME_SIZE && !FName(*Name).IsNone());
	return true;
}

namespace UE::EntityMetaData::Tests::GeneratedStructs
{

/** One property of a struct or class built for a test: its name, its type, and its C static array size (ArrayDim). */
struct FTestField
{
	enum class EType : uint8
	{
		Int32,
		Int64,
		UInt64,
		UInt8,
	};

	FName Name;
	EType Type = EType::Int32;
	int32 ArrayDim = 1;
};

static FProperty* MakeTestField(FFieldVariant InOwner, const FTestField& InField)
{
	FProperty* Property = nullptr;
	switch (InField.Type)
	{
	case FTestField::EType::Int32:
		Property = new FIntProperty(InOwner, InField.Name);
		break;
	case FTestField::EType::Int64:
		Property = new FInt64Property(InOwner, InField.Name);
		break;
	case FTestField::EType::UInt64:
		Property = new FUInt64Property(InOwner, InField.Name);
		break;
	case FTestField::EType::UInt8:
		Property = new FByteProperty(InOwner, InField.Name);
		break;
	}
	check(Property != nullptr);
	Property->ArrayDim = InField.ArrayDim;
	return Property;
}

/** A generated struct with InFields, in that order. */
static const UScriptStruct* MakeTestStruct(const TCHAR* InName, TConstArrayView<FTestField> InFields)
{
	return UE::EntityMetaData::Generated::MakeGeneratedStruct(UE::EntityMetaData::Generated::MakeGeneratedStructName(TEXT("Test"), InName), [InFields](UScriptStruct& InOwner, TArray<FProperty*>& OutFields)
	{
		for (const FTestField& Field : InFields)
		{
			OutFields.Add(MakeTestField(&InOwner, Field));
		}
	});
}

/** A class of the transient package, deriving from UObject, with InFields; marked as garbage by the caller when done. */
static UClass* MakeTestClass(const TCHAR* InBaseName, TConstArrayView<FTestField> InFields)
{
	UPackage* Package = GetTransientPackage();
	UClass* Class = NewObject<UClass>(Package, MakeUniqueObjectName(Package, UClass::StaticClass(), InBaseName), RF_Public | RF_Transient);
	Class->SetSuperStruct(UObject::StaticClass());
	// AddCppProperty prepends to the property list
	for (int32 Index = InFields.Num() - 1; Index >= 0; --Index)
	{
		Class->AddCppProperty(MakeTestField(Class, InFields[Index]));
	}
	Class->Bind();
	Class->StaticLink(/*bRelinkExistingProperties*/ true);
	Class->AssembleReferenceTokenStream();
	return Class;
}

} // namespace UE::EntityMetaData::Tests::GeneratedStructs

/**
 * A payload mapping copies integers in the source's signedness and refuses what the destination cannot hold, across signs too:
 *   - a uint64 above INT64_MAX into a uint64: copied;
 *   - the same value into an int64: out of range, the field keeps its seed (read as signed it would be negative, and an int64 holds that);
 *   - an int64 of -1 into a uint64: out of range, the field keeps its seed (a uint64 would hold it as 2^64 - 1);
 *   - an int64 of 200 into a uint8: copied.
 * And a C static array of two ints is copied whole into one of two ints.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataPayloadMappingIntegerCopiesTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Rules.PayloadMappingIntegerCopies", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataPayloadMappingIntegerCopiesTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;
	using EType = FTestField::EType;

	const FName BigToUnsigned(TEXT("BigToUnsigned"));
	const FName BigToSigned(TEXT("BigToSigned"));
	const FName NegativeToUnsigned(TEXT("NegativeToUnsigned"));
	const FName SmallToByte(TEXT("SmallToByte"));
	const FName Pair(TEXT("Pair"));
	const FTestField SourceFields[] = { { BigToUnsigned, EType::UInt64 }, { BigToSigned, EType::UInt64 }, { NegativeToUnsigned, EType::Int64 }, { SmallToByte, EType::Int64 }, { Pair, EType::Int32, 2 } };
	const FTestField DestinationFields[] = { { BigToUnsigned, EType::UInt64 }, { BigToSigned, EType::Int64 }, { NegativeToUnsigned, EType::UInt64 }, { SmallToByte, EType::UInt8 }, { Pair, EType::Int32, 2 } };
	const UScriptStruct* Source = MakeTestStruct(TEXT("PayloadMappingIntegerCopiesSource"), SourceFields);
	const UScriptStruct* Destination = MakeTestStruct(TEXT("PayloadMappingIntegerCopiesDestination"), DestinationFields);
	UTEST_NOT_NULL("The source test struct was made", Source);
	UTEST_NOT_NULL("The destination test struct was made", Destination);

	const uint64 Big = (uint64(1) << 63) + 5;
	FInstancedStruct SourceValue(Source);
	uint8* SourceMemory = SourceValue.GetMutableMemory();
	*Source->FindPropertyByName(BigToUnsigned)->ContainerPtrToValuePtr<uint64>(SourceMemory) = Big;
	*Source->FindPropertyByName(BigToSigned)->ContainerPtrToValuePtr<uint64>(SourceMemory) = Big;
	*Source->FindPropertyByName(NegativeToUnsigned)->ContainerPtrToValuePtr<int64>(SourceMemory) = -1;
	*Source->FindPropertyByName(SmallToByte)->ContainerPtrToValuePtr<int64>(SourceMemory) = 200;
	*Source->FindPropertyByName(Pair)->ContainerPtrToValuePtr<int32>(SourceMemory, 0) = 11;
	*Source->FindPropertyByName(Pair)->ContainerPtrToValuePtr<int32>(SourceMemory, 1) = 12;

	// The seeds the fields keep when nothing is written
	FInstancedStruct DestinationValue(Destination);
	uint8* DestinationMemory = DestinationValue.GetMutableMemory();
	*Destination->FindPropertyByName(BigToSigned)->ContainerPtrToValuePtr<int64>(DestinationMemory) = 7;
	*Destination->FindPropertyByName(NegativeToUnsigned)->ContainerPtrToValuePtr<uint64>(DestinationMemory) = 9;

	UE::EntityMetaData::Rules::FPayloadMapping Mapping;
	Mapping.Name = TEXT("GeneratedStructsTest.IntegerCopies");
	Mapping.GetDestinationStruct = [Destination]() { return Destination; };
	const UE::EntityMetaData::Rules::FPayloadMappingApplyResult Result = UE::EntityMetaData::Rules::FPayloadMappingTestAccess::ApplyFieldsToStruct(Mapping, *Source, SourceMemory, *Destination, DestinationMemory);

	TestFalse(TEXT("The mapping was applied"), Result.bNotApplied);
	TestEqual(TEXT("Three fields were filled"), Result.NumFilled, 3);
	TestTrue(TEXT("The two out-of-range sources are reported, and only those"), Result.FailedSources.Num() == 2 && Result.FailedSources.Contains(BigToSigned) && Result.FailedSources.Contains(NegativeToUnsigned));
	TestTrue(TEXT("A uint64 above INT64_MAX is copied into a uint64"), *Destination->FindPropertyByName(BigToUnsigned)->ContainerPtrToValuePtr<uint64>(DestinationMemory) == Big);
	TestTrue(TEXT("A uint64 above INT64_MAX leaves an int64 at its seed"), *Destination->FindPropertyByName(BigToSigned)->ContainerPtrToValuePtr<int64>(DestinationMemory) == 7);
	TestTrue(TEXT("-1 leaves a uint64 at its seed"), *Destination->FindPropertyByName(NegativeToUnsigned)->ContainerPtrToValuePtr<uint64>(DestinationMemory) == 9);
	TestTrue(TEXT("200 is copied into a uint8"), *Destination->FindPropertyByName(SmallToByte)->ContainerPtrToValuePtr<uint8>(DestinationMemory) == 200);
	TestTrue(TEXT("Both elements of a static array are copied"), *Destination->FindPropertyByName(Pair)->ContainerPtrToValuePtr<int32>(DestinationMemory, 0) == 11 && *Destination->FindPropertyByName(Pair)->ContainerPtrToValuePtr<int32>(DestinationMemory, 1) == 12);
	return true;
}

/**
 * A payload mapping refuses to copy a C static array into one of another size: the copy would read past the source's elements. Checked by
 * the readers' validation (ValidateForReaders) of a mapping from a class with Pair and Wide, two arrays of two ints, onto a struct with Pair
 * (two ints, copied) and Wide (four ints, an error).
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataPayloadMappingStaticArraySizeTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Rules.PayloadMappingStaticArraySize", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataPayloadMappingStaticArraySizeTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;
	using EType = FTestField::EType;

	const FName Pair(TEXT("Pair"));
	const FName Wide(TEXT("Wide"));
	const FTestField SourceFields[] = { { Pair, EType::Int32, 2 }, { Wide, EType::Int32, 2 } };
	const FTestField DestinationFields[] = { { Pair, EType::Int32, 2 }, { Wide, EType::Int32, 4 } };
	UClass* SourceClass = MakeTestClass(TEXT("EntityMetaDataTestStaticArraySource"), SourceFields);
	ON_SCOPE_EXIT
	{
		SourceClass->MarkAsGarbage();
	};
	const UScriptStruct* Destination = MakeTestStruct(TEXT("PayloadMappingStaticArrayDestination"), DestinationFields);
	UTEST_NOT_NULL("The test struct was made", Destination);

	UE::EntityMetaData::Rules::FPayloadMapping Mapping;
	Mapping.Name = TEXT("GeneratedStructsTest.StaticArraySize");
	Mapping.GetSourceClass = [SourceClass]() -> const UClass* { return SourceClass; };
	Mapping.GetDestinationStruct = [Destination]() { return Destination; };
	TArray<FString> Errors;
	Mapping.ValidateForReaders(Errors);
	TestEqual(*FString::Printf(TEXT("One error (%s)"), *FString::Join(Errors, TEXT("; "))), Errors.Num(), 1);
	TestTrue(TEXT("The error names Wide"), Errors.Num() == 1 && Errors[0].Contains(TEXT(".Wide (")));
	return true;
}

/**
 * IsPayloadMappingUsable does not keep its answer for a name no mapping has yet: asked before a mapping of that name is registered (false),
 * then after (true, the mapping fits). The mapping stays registered for the session, so a second run of the test only checks the second
 * answer.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataPayloadMappingLateRegistrationTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Rules.PayloadMappingLateRegistration", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataPayloadMappingLateRegistrationTest::RunTest(const FString& Parameters)
{
	const FName Name(TEXT("GeneratedStructsTest.LateRegistration"));
	if (UE::EntityMetaData::Rules::FindPayloadMapping(Name) == nullptr)
	{
		TestFalse(TEXT("A name with no mapping is not usable"), UE::EntityMetaData::Rules::IsPayloadMappingUsable(Name));
		UE::EntityMetaData::Rules::FPayloadMapping Mapping;
		Mapping.Name = Name;
		Mapping.GetSourceClass = []() -> const UClass* { return UEntityMetaDataTestMappingSource::StaticClass(); };
		Mapping.GetDestinationStruct = []() -> const UScriptStruct* { return FEntityMetaDataTestMappingDestination::StaticStruct(); };
		UE::EntityMetaData::Rules::RegisterPayloadMapping(MoveTemp(Mapping));
	}
	UTEST_TRUE("The mapping is registered", UE::EntityMetaData::Rules::FindPayloadMapping(Name) != nullptr);
	TestTrue(TEXT("Once registered, the mapping is usable"), UE::EntityMetaData::Rules::IsPayloadMappingUsable(Name));
	return true;
}

/**
 * FindPayloadValue matches the payload field by Verse name case-sensitively: a payload struct with the Verse fields Color (value 1) and color
 * (value 2), reflected under two mangled names, gives each name its own field.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposedComponentFindPayloadValueCaseTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.FindPayloadValueIsCaseSensitive", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposedComponentFindPayloadValueCaseTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const FName UpperColor(TEXT("Color"));
	const FName LowerColor(TEXT("color"));
	const FTestField Fields[] = { { ::Verse::Names::VersePropToUEFName(TEXT("Color")) }, { ::Verse::Names::VersePropToUEFName(TEXT("color")) } };
	const UScriptStruct* Payload = MakeTestStruct(TEXT("FindPayloadValueCase"), Fields);
	UTEST_NOT_NULL("The test struct was made", Payload);

	FEntityMetaDataComposedComponent Component;
	Component.Payload.InitializeAs(Payload);
	*Payload->FindPropertyByName(Fields[0].Name)->ContainerPtrToValuePtr<int32>(Component.Payload.GetMutableMemory()) = 1;
	*Payload->FindPropertyByName(Fields[1].Name)->ContainerPtrToValuePtr<int32>(Component.Payload.GetMutableMemory()) = 2;

	for (const TPair<FName, int32>& Expected : { TPair<FName, int32>(UpperColor, 1), TPair<FName, int32>(LowerColor, 2) })
	{
		const FProperty* Field = nullptr;
		const int32* Value = static_cast<const int32*>(Component.FindPayloadValue(Expected.Key, &Field));
		TestTrue(*FString::Printf(TEXT("%s finds its own field (value %d)"), *Expected.Key.ToString(), Value != nullptr ? *Value : -1), Value != nullptr && *Value == Expected.Value);
	}
	return true;
}

/**
 * IsUnrecordedValueSet also finds a value saved under a previous name of the property: a class with a property Origin, a property redirect
 * OldOrigin -> Origin on that class, and a component whose levels saved the hash of OldOrigin. Without the redirect the old name means
 * nothing and the value reads as not set.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataComposedComponentUnrecordedValueRedirectTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Record.UnrecordedValueSetFollowsRedirects", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataComposedComponentUnrecordedValueRedirectTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const FName Origin(TEXT("Origin"));
	const FName OldOrigin(TEXT("UnrecordedValueRedirectTest_OldOrigin"));
	const FTestField Fields[] = { { Origin } };
	UClass* Class = MakeTestClass(TEXT("EntityMetaDataTestUnrecordedValueRedirect"), Fields);
	ON_SCOPE_EXIT
	{
		Class->MarkAsGarbage();
	};

	FEntityMetaDataComposedComponent Component;
	Component.Class = Class;
	Component.UnrecordedSavedValuesOfAllLevels.Add(UE::EntityMetaData::Generated::HashPropertyPath(OldOrigin.ToString()));
	TestFalse(TEXT("Without a redirect, a value saved under another name does not set Origin"), Component.IsUnrecordedValueSet(*Class, Origin));

	TArray<FCoreRedirect> Redirects;
	Redirects.Emplace(ECoreRedirectFlags::Type_Property, Class->GetPathName() + TEXT(":") + OldOrigin.ToString(), Class->GetPathName() + TEXT(":") + Origin.ToString());
	FCoreRedirects::AddRedirectList(Redirects, TEXT("EntityMetaDataUnrecordedValueRedirectTest"));
	ON_SCOPE_EXIT
	{
		FCoreRedirects::RemoveRedirectList(Redirects, TEXT("EntityMetaDataUnrecordedValueRedirectTest"));
	};
	TestTrue(TEXT("With the redirect, a value saved under the old name sets Origin"), Component.IsUnrecordedValueSet(*Class, Origin));
	return true;
}

namespace UE::EntityMetaData::Tests::GeneratedStructs
{

/** Renames InProperty to InName for the life of the scope, and drops the generated structs before and after (they hold the names). */
struct FScopedPropertyRename
{
	FScopedPropertyRename(FProperty& InProperty, FName InName)
		: Property(InProperty)
		, OldName(InProperty.GetFName())
	{
		UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
		Property.Rename(InName);
	}

	~FScopedPropertyRename()
	{
		Property.Rename(OldName);
		UE::EntityMetaData::Generated::InvalidateGeneratedStructs();
	}

	UE_NONCOPYABLE(FScopedPropertyRename);

	FProperty& Property;
	const FName OldName;
};

} // namespace UE::EntityMetaData::Tests::GeneratedStructs

/**
 * A subobject field and a value of the subobject whose property names are 600 characters each: the value's path is 1201 characters,
 * longer than any name (NAME_SIZE 1024), and every step works with it, none making one name of it.
 *
 * Shown with UEntityMetaDataTestSelfNest, whose subobject field Inner and value Weight are renamed for the test (rules recording both):
 *   - the generated structs: the payload holds Inner's struct, which holds Weight;
 *   - the header saved and read back with an Add at the long key (EncodeStructDelta, DecodeStructDelta);
 *   - a value saved unrecorded at the long path (UnrecordedSavedValues holds the hash of its text) is found again by stale-path collection
 *     (CollectStaleFields), under its full path;
 *   - the path's display text (MakeDisplayPath) is the whole text.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsLongPathsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.LongPaths", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsLongPathsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;
	using UE::EntityMetaData::Tests::GeneratedUtils::FTestRecordTables;

	UClass& Class = *UEntityMetaDataTestSelfNest::StaticClass();
	FProperty* InnerProperty = Class.FindPropertyByName(GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestSelfNest, Inner));
	FProperty* WeightProperty = Class.FindPropertyByName(GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestSelfNest, Weight));
	UTEST_NOT_NULL("UEntityMetaDataTestSelfNest has Inner", InnerProperty);
	UTEST_NOT_NULL("UEntityMetaDataTestSelfNest has Weight", WeightProperty);
	const FName LongInner(*(TEXT("Inner") + FString::ChrN(595, TEXT('I'))));
	const FName LongWeight(*(TEXT("Weight") + FString::ChrN(594, TEXT('W'))));
	const FScopedTestRules Rules(Class);
	const FScopedPropertyRename InnerRename(*InnerProperty, LongInner);
	const FScopedPropertyRename WeightRename(*WeightProperty, LongWeight);
	const FMetaDataUseScope UseScope;

	const FEntityMetaDataRecordPath InnerPath(LongInner);
	const FEntityMetaDataRecordPath ValuePath = InnerPath.Join(LongWeight);
	TestEqual(TEXT("The value's path text is 1201 characters"), ValuePath.ToString().Len(), 1201);

	FEntityMetaDataComponentHeader Header;
	Header.SubObjects.Add(InnerPath).SubObjectName = TEXT("Inner");
	Header.SubObjectClasses.Add(InnerPath, FSoftClassPath(&Class));
	const UScriptStruct* Payload = GetPayloadStruct(Class, Header);
	const UScriptStruct* InnerType = GetGeneratedStruct(Class, Header, InnerPath);
	UTEST_NOT_NULL("The payload struct was made", Payload);
	UTEST_NOT_NULL("Inner's generated struct was made", InnerType);
	const FStructProperty* InnerField = CastField<FStructProperty>(Payload->FindPropertyByName(LongInner));
	TestTrue(TEXT("The payload holds Inner's struct under Inner's name"), InnerField != nullptr && InnerField->Struct == InnerType);
	TestNotNull(TEXT("Inner's struct holds Weight"), InnerType->FindPropertyByName(LongWeight));

	// The header saved with an Add at the long key, and read back
	FEntityMetaDataSavedComponentHeader Parent;
	FEntityMetaDataSavedComponentHeader Level = static_cast<const FEntityMetaDataSavedComponentHeader&>(Header);
	FOverriddenPropertySet Overrides;
	{
		const FMapProperty* MapProperty = CastFieldChecked<FMapProperty>(FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentHeader, SubObjects)));
		FOverriddenPropertyNode& Root = Overrides.GetRootOverriddenPropertyNode();
		Root.SetOperation(EOverriddenPropertyOperation::Modified);
		FOverriddenPropertyNode* MapNode = Overrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Modified, Root, FOverriddenPropertyNodeID(MapProperty));
		Overrides.RestoreSubPropertyOperation(EOverriddenPropertyOperation::Add, *MapNode, FOverriddenPropertyNodeID::FromMapKey(MapProperty->KeyProp, &InnerPath));
	}
	FTestRecordTables Tables;
	TArray<uint8> Bytes;
	UTEST_TRUE("The header with the long key was written", Record::EncodeStructDelta(*FEntityMetaDataSavedComponentHeader::StaticStruct(), &Level, &Parent, Overrides, Tables.Tables, Bytes));
	FEntityMetaDataSavedComponentHeader ReadHeader;
	FOverriddenPropertySet ReadOverrides;
	const Record::FRecordTables ReadTables(TConstArrayView<FName>(Tables.NameTable), TConstArrayView<FSoftObjectPath>(Tables.AssetPathTable));
	UTEST_TRUE("The header with the long key was read", Record::DecodeStructDelta(*FEntityMetaDataSavedComponentHeader::StaticStruct(), &Parent, Bytes, ReadTables, &ReadHeader, ReadOverrides));
	TestTrue(TEXT("The long key is read back"), ReadHeader.SubObjects.Contains(InnerPath));

	// A value saved unrecorded at the long path is found by stale-path collection
	Header.UnrecordedSavedValues.Add(Generated::HashPropertyPath(ValuePath.ToString()));
	TArray<FEntityMetaDataRecordPath> RecordedSince;
	TestTrue(TEXT("The value saved unrecorded at the long path is recorded now"), Compose::CollectStaleFields(Class, &Header, RecordedSince));
	TestTrue(TEXT("Under its full path"), RecordedSince.Contains(ValuePath));

	// The display text is the whole text: each segment as its property's name
	TestEqual(TEXT("The display text of the long path"), Read::MakeDisplayPath(ValuePath).Len(), ValuePath.ToString().Len());
	return true;
}

/**
 * An array element whose segment "Field[Element]" is 1030 characters: no generated struct field can be named after it, so the payload of a
 * header listing it has no generated struct (a decode of such a level fails, a capture reads not representable). No name is made, nothing
 * crashes.
 *
 * Shown with UEntityMetaDataTestArrayHolder, an element of its array Details named with 1020 characters.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsLongElementSegmentTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.LongElementSegment", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsLongElementSegmentTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData;
	using namespace UE::EntityMetaData::Tests::GeneratedStructs;

	const UClass& HolderClass = *UEntityMetaDataTestArrayHolder::StaticClass();
	const FScopedTestRules Rules(HolderClass);
	const FName Element(*FString::ChrN(1020, TEXT('E')));
	const FEntityMetaDataRecordPathSegment Segment(GET_MEMBER_NAME_CHECKED(UEntityMetaDataTestArrayHolder, Details), Element);
	FName SegmentName;
	UTEST_FALSE("The segment of 1030 characters makes no name", Segment.TryMakeName(SegmentName));

	FEntityMetaDataComponentHeader Header;
	const FEntityMetaDataRecordPath ElementPath(Segment);
	Header.SubObjects.Add(ElementPath).SubObjectName = Element;
	Header.SubObjectClasses.Add(ElementPath, FSoftClassPath(UEntityMetaDataTestDetail::StaticClass()));
	TestNull(TEXT("The payload of a header listing that element has no generated struct"), GetPayloadStruct(HolderClass, Header));
	TestTrue(TEXT("The element's own struct is still made (its path is not a name)"), GetGeneratedStruct(HolderClass, Header, ElementPath) != nullptr);
	return true;
}

/**
 * Class paths are looked up as top-level asset paths, never as one name of the whole path (FindClassFollowingRedirects, FindClassOfPath):
 *   - a class at its own path is found, the redirected path being that path;
 *   - a class redirect to a class is followed, the redirected path being the class's path;
 *   - a class redirect whose target is written inside another object ("<package>.<outer>:<object>") finds no class: the engine drops the
 *     outer from the result (measured), and a result that kept one would be refused (a null redirected path);
 *   - an FSoftClassPath finds the same class (FindClassOfPath).
 * Shown with UEntityMetaDataTestPoint and redirects registered for the test from two class paths no class has.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataGeneratedStructsClassPathRedirectsTest, UE_ENTITY_METADATA_AUTOMATIC_TESTS ".Generated.Structs.ClassPathRedirects", UE_ENTITY_METADATA_AUTOMATIC_TEST_FLAGS)
bool FEntityMetaDataGeneratedStructsClassPathRedirectsTest::RunTest(const FString& Parameters)
{
	using namespace UE::EntityMetaData::Generated;

	UClass* PointClass = UEntityMetaDataTestPoint::StaticClass();
	const FTopLevelAssetPath PointPath(PointClass);
	const FTopLevelAssetPath OldPath(PointPath.GetPackageName(), FName(TEXT("EntityMetaDataTestClassPathRedirects_OldPoint")));
	const FTopLevelAssetPath OldOuterPath(PointPath.GetPackageName(), FName(TEXT("EntityMetaDataTestClassPathRedirects_OldOuter")));
	TArray<FCoreRedirect> Redirects;
	Redirects.Emplace(ECoreRedirectFlags::Type_Class, OldPath.ToString(), PointPath.ToString());
	Redirects.Emplace(ECoreRedirectFlags::Type_Class, OldOuterPath.ToString(), PointPath.ToString() + TEXT(":Inner"));
	FCoreRedirects::AddRedirectList(Redirects, TEXT("EntityMetaDataClassPathRedirectsTest"));
	ON_SCOPE_EXIT
	{
		FCoreRedirects::RemoveRedirectList(Redirects, TEXT("EntityMetaDataClassPathRedirectsTest"));
		InvalidateGeneratedStructs();
	};
	InvalidateGeneratedStructs();

	FTopLevelAssetPath Redirected;
	TestTrue(TEXT("A class at its own path is found"), FindClassFollowingRedirects(PointPath, Redirected) == PointClass && Redirected == PointPath);
	TestTrue(TEXT("A class redirect to a class is followed"), FindClassFollowingRedirects(OldPath, Redirected) == PointClass && Redirected == PointPath);
	// Measured: for a top-level old name, the engine's class redirect drops the outer of a target written "<package>.<outer>:<object>"
	// (its result is "<package>.<object>"), so no class is found there; a result that kept an outer would be refused
	TestNull(TEXT("A class redirect whose target is written inside another object finds no class"), FindClassFollowingRedirects(OldOuterPath, Redirected));
	const FCoreRedirectObjectName EngineResult = FCoreRedirects::GetRedirectedName(ECoreRedirectFlags::Type_Class, FCoreRedirectObjectName(OldOuterPath));
	AddInfo(FString::Printf(TEXT("engine redirect result '%s' (outer '%s'), redirected path '%s'"), *EngineResult.ToString(), *EngineResult.OuterName.ToString(), *Redirected.ToString()));
	TestTrue(TEXT("The redirected path is the engine's result when it has no outer, else null"), EngineResult.OuterName.IsNone() ? Redirected == FTopLevelAssetPath(EngineResult.PackageName, EngineResult.ObjectName) : Redirected.IsNull());
	TestTrue(TEXT("An FSoftClassPath finds the class through its redirect"), FindClassOfPath(FSoftClassPath(OldPath.ToString())) == PointClass);
	TestTrue(TEXT("The null path finds nothing"), FindClassFollowingRedirects(FTopLevelAssetPath(), Redirected) == nullptr && Redirected.IsNull());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
