// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Editor.h"
#include "Engine/World.h"
#include "EntityClassMetaData.h"
#include "Tests/Parity/EntityMetaDataCombinationMatrix.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "Tests/EntityMetaDataGymLookup.h"
#include "EntityMetaDataPackageScan.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/Record/EntityMetaDataRecordPath.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "Read/EntityMetaDataResolvePrivate.h"
#include "Read/EntityMetaDataReaders.h"
#include "Read/EntityMetaDataNodeReaders.h"
#include "Read/EntityMetaDataResolvedEntityTree.h"
#include "EntityMetaDataStore.h"
#include "Tests/EntityMetaDataTestUtils.h"
#include "Tests/EntityMetaDataReadTestUtils.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/Record/EntityMetaDataRecordFormat.h"
#include "MetaData/Record/EntityMetaDataRecordFormatInternal.h"
#include "Read/EntityMetaDataReadersPrivate.h"
#include "EntityPrefab.h"
#include "FileHelpers.h"
#include "HAL/FileManager.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "LevelEntity.h"
#include "Misc/FileHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "SceneGraphUtil.h"
#include "Interfaces/IPluginManager.h"
#include "UObject/CoreRedirects.h"
#include "UObject/OverridableManager.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectIterator.h"

namespace UE::EntityMetaData::Tests::NestedSubObjects
{

using namespace UE::EntityMetaData::Tests::CombinationMatrix;
using UE::EntityMetaData::Tests::Utils::AddComponentNamed;
using UE::EntityMetaData::Tests::Utils::SavePrefab;
using UE::EntityMetaData::Tests::Utils::FindComponentNamed;

static const TCHAR* const MapName = TEXT("NSO_Map");
static const TCHAR* const HolderComponentName = TEXT("H");
static const TCHAR* const HolderClassName = TEXT("entity_metadata_nested_holder_component");
static const TCHAR* const HolderBClassName = TEXT("entity_metadata_nested_holder_b_component");
static const TCHAR* const HolderCClassName = TEXT("entity_metadata_nested_holder_c_component");
static const TCHAR* const DetailClassName = TEXT("entity_metadata_nested_detail");
static const TCHAR* const DetailAltClassName = TEXT("entity_metadata_nested_detail_alt");
static const TCHAR* const ZDetailClassName = TEXT("entity_metadata_nested_zdetail");
static const TCHAR* const NoiseSubClassName = TEXT("entity_metadata_nested_noise_sub");
static const TCHAR* const RenameHolderClassName = TEXT("entity_metadata_nested_rename_holder_component");
static const TCHAR* const RenamePartClassName = TEXT("entity_metadata_nested_rename_part");
static const TCHAR* const SwapHolderClassName = TEXT("entity_metadata_nested_rename_swap_holder_component");
static const TCHAR* const TwoSlotHolderClassName = TEXT("entity_metadata_nested_two_slot_holder_component");

/** The run's content folder (UE::EntityMetaData::Tests::FScopedTestContentFolder), set by the test for its duration. */
static FString GProbeFolder;

static FString ProbeFolder()
{
	return GProbeFolder;
}

static FString PrefabPackage(const TCHAR* InKey)
{
	return ProbeFolder() / FString::Printf(TEXT("NSO_Prefab_%s"), InKey);
}

static FString MapPackage()
{
	return ProbeFolder() / MapName;
}

/** The Verse file of the rename cases, written by the Write and Rename steps (not in source control; deleted at the end of the test). */
static FString RenameVerseFile()
{
	return FPaths::Combine(FPaths::ProjectPluginsDir(), TEXT("VerseContent/Content/EntityMetaDataNestedRename"), TEXT("entity_metadata_nested_rename_types.verse"));
}

/**
 * Source of the rename cases' types: a component with a subobject field and an array of subobjects, under the given field names; and a component
 * whose field Swap holds by default an object of InSwapDefault, entity_metadata_nested_rename_part or its subclass
 * entity_metadata_nested_rename_part_alt (the class default's subobject keeps its name, Swap, and changes class).
 */
static FString RenameVerseSource(const TCHAR* InSingleName, const TCHAR* InArrayName, const TCHAR* InSwapDefault)
{
	return FString::Printf(TEXT("using { /Verse.org/SceneGraph }\r\nusing { /Verse.org/Simulation }\r\n\r\n# Test types of ManualOnly.EntityMetaData.Parity.NestedSubObjects (written and deleted by the test)\r\n%s<public> := class<concrete>:\r\n    @editable\r\n    var Scale<public> : float = 1.0\r\n\r\n%s<public> := class<final_super>(component):\r\n    @editable\r\n    var %s<public> : %s = %s{}\r\n\r\n    @editable\r\n    var %s<public> : []%s = array{%s{}, %s{}}\r\n"),
		RenamePartClassName, RenameHolderClassName, InSingleName, RenamePartClassName, RenamePartClassName, InArrayName, RenamePartClassName, RenamePartClassName, RenamePartClassName)
		+ FString::Printf(TEXT("\r\nentity_metadata_nested_rename_part_alt<public> := class<concrete>(%s):\r\n    @editable\r\n    var Tint<public> : float = 0.0\r\n\r\n%s<public> := class<final_super>(component):\r\n    @editable\r\n    var Swap<public> : %s = %s{}\r\n"),
		RenamePartClassName, SwapHolderClassName, RenamePartClassName, InSwapDefault);
}

/** The map's instances: which prefab each is an instance of. */
static const TArray<TPair<const TCHAR*, const TCHAR*>>& InstanceSpecs()
{
	static const TArray<TPair<const TCHAR*, const TCHAR*>> Specs = {
		{ TEXT("NSO_I_Ctrl"), TEXT("P") },
		{ TEXT("NSO_I_D2"), TEXT("P") },
		{ TEXT("NSO_I_D3"), TEXT("P") },
		{ TEXT("NSO_I_Cls"), TEXT("P") },
		{ TEXT("NSO_I_New"), TEXT("P") },
		{ TEXT("NSO_I_ElemEdit"), TEXT("P") },
		{ TEXT("NSO_I_ElemD3"), TEXT("P") },
		{ TEXT("NSO_I_Add"), TEXT("P") },
		{ TEXT("NSO_I_Remove"), TEXT("P") },
		{ TEXT("NSO_P2_Ctrl"), TEXT("P2") },
		{ TEXT("NSO_P2_Elem"), TEXT("P2") },
		{ TEXT("NSO_P2_Add"), TEXT("P2") },
		{ TEXT("NSO_C_Cls"), TEXT("PC") },
		{ TEXT("NSO_C_D2"), TEXT("PC") },
		{ TEXT("NSO_N_Ctrl"), TEXT("PN") },
		{ TEXT("NSO_N_Elem"), TEXT("PN") },
		{ TEXT("NSO_N_Add"), TEXT("PN") },
		{ TEXT("NSO_N_Single"), TEXT("PN") },
		{ TEXT("NSO_W_Ctrl"), TEXT("PW") },
		{ TEXT("NSO_W_Edit"), TEXT("PW") },
		{ TEXT("NSO_Z_Ctrl"), TEXT("PZ") },
		{ TEXT("NSO_Z_New"), TEXT("PZ") },
		{ TEXT("NSO_S_Ctrl"), TEXT("PS") },
		{ TEXT("NSO_S_D2"), TEXT("PS") },
		{ TEXT("NSO_S_D3"), TEXT("PS") },
		{ TEXT("NSO_L_Ctrl"), TEXT("PL") },
		{ TEXT("NSO_L_D3"), TEXT("PL") },
		{ TEXT("NSO_R_Mod"), TEXT("PRD") },
		{ TEXT("NSO_R1_D2"), TEXT("PR") },
		{ TEXT("NSO_R2_Ctrl"), TEXT("PR2") },
		{ TEXT("NSO_R2_D2"), TEXT("PR2") },
		{ TEXT("NSO_R_ModAlt"), TEXT("PR2D") },
		{ TEXT("NSO_R_Add"), TEXT("PTD") },
		{ TEXT("NSO_R_AddAlt"), TEXT("PT2D") },
	};
	return Specs;
}

/**
 * The KEB_InstanceSubObjectKeepsSavedClass scenario with the instance inside a prefab's package. PW is the prefab that adds the swap
 * holder; PWN is a prefab whose children NSO_WN_Edit and NSO_WN_Ctrl are instances of PW (NSO_WN_Edit sets Swap.Scale 9 at PWN's level,
 * NSO_WN_Ctrl sets nothing). The map places PWN twice: NSO_WN_Root (the authoring root, replaced by an instance of PWN) and NSO_WN_Inst,
 * whose NSO_WN_Ctrl sets Swap.Scale 7 at the map's level. Checked per child, keyed "<instance>/<child>".
 */
static const TCHAR* const NestedSwapInstances[] = { TEXT("NSO_WN_Root"), TEXT("NSO_WN_Inst") };
static const TCHAR* const NestedSwapChildren[] = { TEXT("NSO_WN_Edit"), TEXT("NSO_WN_Ctrl") };

/**
 * Plain entities of the map with a holder of their own, created at the map's level and so saved whole:
 * - NSO_N_Plain, with the rename holder (Part.Scale 3; the Rename step renames the field Part to One);
 * - NSO_W_Plain, with the swap holder (Swap.Scale 4; the Rename step changes the class of the class default's Swap object, under the same
 *   name).
 * The holders' single fields hold the objects instancing gives, whose references the save does not write
 * (RecordLoadingRules::IsReferenceInstancedFromArchetype).
 */
static const TCHAR* const PlainHolderEntities[] = { TEXT("NSO_N_Plain"), TEXT("NSO_W_Plain") };

/** The live (not reinstanced away) class of that name; Verse prefixes the content subfolder ("<Folder>-<name>"). */
static UClass* FindLiveClass(const FString& InName)
{
	return UE::EntityMetaData::Tests::Utils::FindLiveVerseClass(InName, /*bInExactNameToo*/ true);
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

static verse::entity* FindChildNamed(const verse::entity& InParent, const TCHAR* InName)
{
	for (TNonNullPtr<verse::entity> Child : InParent.GetEntities())
	{
		if (UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Child->GetFName()) == FName(InName))
		{
			return Child.Get();
		}
	}
	return nullptr;
}

static verse::component* HolderOf(const UEntityPrefab* InPrefab)
{
	const verse::entity* Root = PrefabRootOf(InPrefab);
	return Root != nullptr ? FindComponentNamed(*Root, HolderComponentName) : nullptr;
}

static UObject* GetObjectField(const UObject& InObject, FName InName)
{
	const FObjectProperty* Field = CastField<FObjectProperty>(FindByVerseName(InObject.GetClass(), InName));
	return Field != nullptr ? Field->GetObjectPropertyValue_InContainer(&InObject) : nullptr;
}

static TArray<UObject*> GetArrayField(const UObject& InObject, FName InName)
{
	TArray<UObject*> Elements;
	const FArrayProperty* Field = CastField<FArrayProperty>(FindByVerseName(InObject.GetClass(), InName));
	const FObjectProperty* Inner = Field != nullptr ? CastField<FObjectProperty>(Field->Inner) : nullptr;
	if (Inner != nullptr)
	{
		FScriptArrayHelper Helper(Field, Field->ContainerPtrToValuePtr<void>(&InObject));
		for (int32 Index = 0; Index < Helper.Num(); ++Index)
		{
			Elements.Add(Inner->GetObjectPropertyValue(Helper.GetRawPtr(Index)));
		}
	}
	return Elements;
}

/** The element at InIndex of an array field, or null. */
static UObject* FindElement(const UObject& InObject, FName InArrayName, int32 InIndex)
{
	const TArray<UObject*> Elements = GetArrayField(InObject, InArrayName);
	return Elements.IsValidIndex(InIndex) ? Elements[InIndex] : nullptr;
}

/** An edit of an object field or an array field made through the details panel's override notifications. */
static void EditField(const FProperty* InProperty, EPropertyChangeType::Type InChangeType, TFunctionRef<void()> InChange, UObject& InOutObject)
{
	InOutObject.Modify();
	TArray<FPropertyVisitorInfo> Path = { FPropertyVisitorInfo(InProperty) };
	const FPropertyVisitorPath VisitorPath(MakeArrayView(Path.GetData(), Path.Num()));
	FOverridableManager::Get().PreOverrideProperty(&InOutObject, VisitorPath, InChangeType);
	InChange();
	FOverridableManager::Get().PostOverrideProperty(&InOutObject, VisitorPath, InChangeType);
}

/** A new element or replacement object, created as the details panel creates one (unique name, outer flags). */
static UObject* NewSubObject(UObject& InOuter, UClass* InClass)
{
	EObjectFlags Flags = InOuter.GetMaskedFlags(RF_PropagateToSubObjects);
	if (InOuter.HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
	{
		Flags |= RF_ArchetypeObject;
	}
	return NewObject<UObject>(&InOuter, InClass, NAME_None, Flags);
}

static void SetObjectField(FName InName, UObject* InValue, UObject& InOutObject)
{
	const FObjectProperty* Field = CastFieldChecked<FObjectProperty>(FindByVerseName(InOutObject.GetClass(), InName));
	EditField(Field, EPropertyChangeType::ValueSet, [&]() { Field->SetObjectPropertyValue_InContainer(&InOutObject, InValue); }, InOutObject);
}

/** Replaces the object in a field with a new one of InClass, as the details panel's class picker does. */
static UObject* ReplaceObjectField(FName InName, UClass* InClass, UObject& InOutObject)
{
	UObject* Replacement = NewSubObject(InOutObject, InClass);
	SetObjectField(InName, Replacement, InOutObject);
	return Replacement;
}

static void EditArrayField(FName InName, EPropertyChangeType::Type InChangeType, TFunctionRef<void(FScriptArrayHelper&, const FObjectProperty&)> InChange, UObject& InOutObject)
{
	const FArrayProperty* Field = CastFieldChecked<FArrayProperty>(FindByVerseName(InOutObject.GetClass(), InName));
	EditField(Field, InChangeType, [&]()
	{
		FScriptArrayHelper Helper(Field, Field->ContainerPtrToValuePtr<void>(&InOutObject));
		InChange(Helper, *CastFieldChecked<FObjectProperty>(Field->Inner));
	}, InOutObject);
}

/** Inserts a new element of InClass at InIndex of an array field, as the details panel's insert does. */
static UObject* InsertElement(FName InName, UClass* InClass, int32 InIndex, UObject& InOutObject)
{
	UObject* Element = NewSubObject(InOutObject, InClass);
	EditArrayField(InName, EPropertyChangeType::ArrayAdd, [&](FScriptArrayHelper& Helper, const FObjectProperty& Inner)
	{
		const int32 At = InIndex == INDEX_NONE ? Helper.Num() : InIndex;
		Helper.InsertValues(At, 1);
		Inner.SetObjectPropertyValue(Helper.GetRawPtr(At), Element);
	}, InOutObject);
	return Element;
}

static void RemoveElement(FName InName, int32 InIndex, UObject& InOutObject)
{
	EditArrayField(InName, EPropertyChangeType::ArrayRemove, [&](FScriptArrayHelper& Helper, const FObjectProperty&) { Helper.RemoveValues(InIndex, 1); }, InOutObject);
}

/** A Verse class's name without its content folder prefix ("<Folder>-<name>"). */
static FString ShortClassName(const UClass* InClass)
{
	const FString Name = GetNameSafe(InClass);
	return Name.RightChop(Name.Find(TEXT("-")) + 1);
}

/** Whether DescribeObject shows InProperty of an object: an editable field of the test types. */
static bool IsDescribed(const FProperty& InProperty)
{
	return InProperty.HasAnyPropertyFlags(CPF_Edit) && InProperty.GetOwnerClass() != nullptr && InProperty.GetOwnerClass()->GetName().Contains(TEXT("entity_metadata_nested_"));
}

/**
 * Record rules for the test components: every editable field of the test types, at every depth (the same rules decide below). Registered
 * into InOutRules, for as long as the test keeps InOutRules; nothing when InOutRules holds them already.
 */
static void RegisterRules(TArray<UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules>& InOutRules)
{
	if (!InOutRules.IsEmpty())
	{
		return;
	}
	for (const TCHAR* ClassName : { HolderClassName, RenameHolderClassName, HolderBClassName, HolderCClassName, SwapHolderClassName, TwoSlotHolderClassName })
	{
		const FString Name = ClassName;
		InOutRules.Emplace([Name]() -> const UClass* { return FindLiveClass(Name); }, [](const UObject&)
		{
			UE::EntityMetaData::Rules::FComponentRecordRules RecordRules;
			RecordRules.ShouldRecord = [](const UObject&, const FProperty& Property) { return IsDescribed(Property); };
			return RecordRules;
		});
	}
}

/**
 * An object's editable values, its own fields first, then each subobject field and array of subobjects, recursively:
 * "Scale=2 Noise{Noise:entity_metadata_nested_noise Frequency=3}". Subobjects show their name (Verse mangling stripped) and class.
 */
static FString DescribeObject(const UObject& InObject)
{
	TArray<FString> Parts;
	for (TFieldIterator<FProperty> It(InObject.GetClass()); It; ++It)
	{
		if (!IsDescribed(**It))
		{
			continue;
		}
		const FString Label = ::Verse::Names::UEPropToVerseFName(It->GetFName()).ToString();
		if (const FDoubleProperty* Double = CastField<FDoubleProperty>(*It))
		{
			Parts.Add(FString::Printf(TEXT("%s=%g"), *Label, Double->GetPropertyValue_InContainer(&InObject)));
		}
		else if (const FObjectProperty* ObjectField = CastField<FObjectProperty>(*It))
		{
			const UObject* Value = ObjectField->GetObjectPropertyValue_InContainer(&InObject);
			Parts.Add(Value != nullptr ? FString::Printf(TEXT("%s{%s:%s %s}"), *Label, *UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Value->GetName()), *ShortClassName(Value->GetClass()), *DescribeObject(*Value)) : FString::Printf(TEXT("%s{null}"), *Label));
		}
		else if (const FArrayProperty* ArrayField = CastField<FArrayProperty>(*It))
		{
			TArray<FString> Elements;
			for (const UObject* Element : GetArrayField(InObject, ::Verse::Names::UEPropToVerseFName(It->GetFName())))
			{
				Elements.Add(Element != nullptr ? FString::Printf(TEXT("%s:%s %s"), *UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Element->GetName()), *ShortClassName(Element->GetClass()), *DescribeObject(*Element)) : FString(TEXT("null")));
			}
			Parts.Add(FString::Printf(TEXT("%s[%s]"), *Label, *FString::Join(Elements, TEXT(", "))));
		}
	}
	return FString::Join(Parts, TEXT(" "));
}

/**
 * DescribeObject of the metadata: the object of InClass at InSubObjectPropertyPath of a resolved holder component, its value of InType at InValue,
 * through the readers (FindSubObjectValue, FindSubObjectClass, GetSubObjectElements), in the same form.
 */
static FString DescribeRecorded(const FEntityMetaDataComposedComponent& InComponent, const UClass& InClass, const FEntityMetaDataRecordPath& InSubObjectPropertyPath, const UScriptStruct* InType, const void* InValue)
{
	using namespace UE::EntityMetaData::Generated;
	const FEntityMetaDataComponentHeader* Header = InComponent.Header.GetPtrOrNull();
	TArray<FString> Parts;
	for (TFieldIterator<FProperty> It(&InClass); It; ++It)
	{
		if (!IsDescribed(**It))
		{
			continue;
		}
		const FString Label = ::Verse::Names::UEPropToVerseFName(It->GetFName()).ToString();
		auto DescribeChild = [&](const FEntityMetaDataRecordPath& ChildPath, FString& OutName, FString& OutDescription) -> bool
		{
			const FEntityMetaDataSavedComponentSubObjectEntry* Entry = Header != nullptr ? Header->SubObjects.Find(ChildPath) : nullptr;
			const UClass* ChildClass = InComponent.FindSubObjectClass(ChildPath);
			const UScriptStruct* ChildType = nullptr;
			const void* ChildValue = InComponent.FindSubObjectValue(ChildPath, &ChildType);
			if (Entry == nullptr || ChildClass == nullptr)
			{
				return false;
			}
			OutName = FString::Printf(TEXT("%s:%s"), *UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Entry->SubObjectName.ToString()), *ShortClassName(ChildClass));
			OutDescription = DescribeRecorded(InComponent, *ChildClass, ChildPath, ChildType, ChildValue);
			return true;
		};
		if (CastField<FDoubleProperty>(*It) != nullptr)
		{
			const FDoubleProperty* Field = InType != nullptr ? CastField<FDoubleProperty>(InType->FindPropertyByName(It->GetFName())) : nullptr;
			Parts.Add(Field != nullptr && InValue != nullptr ? FString::Printf(TEXT("%s=%g"), *Label, Field->GetPropertyValue_InContainer(InValue)) : FString::Printf(TEXT("%s=<not recorded>"), *Label));
		}
		else if (CastField<FObjectProperty>(*It) != nullptr)
		{
			FString Name;
			FString Description;
			Parts.Add(DescribeChild(InSubObjectPropertyPath.Join(It->GetFName()), Name, Description) ? FString::Printf(TEXT("%s{%s %s}"), *Label, *Name, *Description) : FString::Printf(TEXT("%s{null}"), *Label));
		}
		else if (CastField<FArrayProperty>(*It) != nullptr)
		{
			TArray<FName> Names;
			InComponent.GetSubObjectElements(InSubObjectPropertyPath.Join(It->GetFName()), Names);
			TArray<FString> Elements;
			for (const FName Element : Names)
			{
				FString Name;
				FString Description;
				Elements.Add(DescribeChild(InSubObjectPropertyPath.Join(It->GetFName(), Element), Name, Description) ? FString::Printf(TEXT("%s %s"), *Name, *Description) : FString::Printf(TEXT("%s:<no value>"), *UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Element.ToString())));
			}
			Parts.Add(FString::Printf(TEXT("%s[%s]"), *Label, *FString::Join(Elements, TEXT(", "))));
		}
	}
	return FString::Join(Parts, TEXT(" "));
}

/** Each subobject's archetype, for the log: "name->archetype path" at every depth. */
static void DescribeArchetypes(const UObject& InObject, TArray<FString>& Out)
{
	for (TFieldIterator<FProperty> It(InObject.GetClass()); It; ++It)
	{
		TArray<const UObject*> Values;
		if (const FObjectProperty* ObjectField = CastField<FObjectProperty>(*It))
		{
			Values.Add(ObjectField->GetObjectPropertyValue_InContainer(&InObject));
		}
		else if (CastField<FArrayProperty>(*It) != nullptr)
		{
			for (const UObject* Element : GetArrayField(InObject, ::Verse::Names::UEPropToVerseFName(It->GetFName())))
			{
				Values.Add(Element);
			}
		}
		for (const UObject* Value : Values)
		{
			if (Value != nullptr && Value->IsIn(&InObject))
			{
				const UObject* Archetype = Value->GetArchetype();
				Out.Add(FString::Printf(TEXT("%s->%s"), *UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Value->GetName()), Archetype != nullptr ? *(Archetype->HasAnyFlags(RF_ClassDefaultObject) ? FString(TEXT("CDO")) : UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Archetype->GetName())) : TEXT("null")));
				DescribeArchetypes(*Value, Out);
			}
		}
	}
}

static FString DescribeHolder(const UObject* InHolder)
{
	if (InHolder == nullptr)
	{
		return TEXT("no holder");
	}
	TArray<FString> Archetypes;
	DescribeArchetypes(*InHolder, Archetypes);
	return FString::Printf(TEXT("%s  (archetypes: %s)"), *DescribeObject(*InHolder), *FString::Join(Archetypes, TEXT(", ")));
}

/**
 * Logs the objects inside a loaded holder with their index in the export table of their package (-1 for an object that is no export of
 * a loaded package, as one renamed out of the way and replaced in the export table): loading post-loads exports in that order.
 */
static void LogLoadOrder(const TCHAR* InLabel, const UObject& InHolder)
{
	TArray<UObject*> Inner;
	GetObjectsWithOuter(&InHolder, Inner, EGetObjectsFlags::IncludeNestedObjects);
	Inner.Insert(const_cast<UObject*>(&InHolder), 0);
	TArray<FString> Parts;
	for (const UObject* Object : Inner)
	{
		Parts.Add(FString::Printf(TEXT("%s:%s #%d"), *UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Object->GetName()), *ShortClassName(Object->GetClass()), Object->GetLinker() != nullptr ? Object->GetLinkerIndex() : -1));
	}
	UE_LOGF(LogTemp, Display, "[NestedSubObjects] load order %ls: %ls", InLabel, *FString::Join(Parts, TEXT(", ")));
}

static void LogFieldFlags(const UClass& InClass)
{
	for (TFieldIterator<FProperty> It(&InClass, EFieldIteratorFlags::ExcludeSuper); It; ++It)
	{
		FString Inner;
		if (const FArrayProperty* Array = CastField<FArrayProperty>(*It))
		{
			Inner = FString::Printf(TEXT(" inner %s flags 0x%llx"), *Array->Inner->GetClass()->GetName(), (uint64)Array->Inner->PropertyFlags);
		}
		UE_LOGF(LogTemp, Display, "[NestedSubObjects] field %ls.%ls: %ls flags 0x%llx%ls; class dynamic instancing %d, has instanced reference %d, compiled from blueprint %d", *InClass.GetName(), *It->GetName(), *It->GetClass()->GetName(), (uint64)It->PropertyFlags, *Inner, InClass.ShouldUseDynamicSubobjectInstancing() ? 1 : 0, InClass.HasAnyClassFlags(CLASS_HasInstancedReference) ? 1 : 0, InClass.HasAnyClassFlags(CLASS_CompiledFromBlueprint) ? 1 : 0);
	}
}

/**
 * What loading gives each instance, measured (DescribeObject of its holder after the Mutate and Rename steps); InRenameMode: the rename
 * cases' Check mode ("none": no redirect, "redirect").
 */
static TMap<FString, FString> ExpectedLoading(const FString& InRenameMode)
{
	TMap<FString, FString> Expected;
	Expected.Add(TEXT("NSO_I_Ctrl"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=13 Noise{Noise:entity_metadata_nested_noise Frequency=12}} Details[EntityMetaDataTests-entity_metadata_nested_detail_0:entity_metadata_nested_detail Scale=11 Noise{Noise:entity_metadata_nested_noise Frequency=16}, Details_Details:entity_metadata_nested_detail Scale=4 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=15}]"));
	Expected.Add(TEXT("NSO_I_D2"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=10 Noise{Noise:entity_metadata_nested_noise Frequency=12}} Details[EntityMetaDataTests-entity_metadata_nested_detail_0:entity_metadata_nested_detail Scale=11 Noise{Noise:entity_metadata_nested_noise Frequency=16}, Details_Details:entity_metadata_nested_detail Scale=4 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=15}]"));
	Expected.Add(TEXT("NSO_I_D3"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=13 Noise{Noise:entity_metadata_nested_noise Frequency=5}} Details[EntityMetaDataTests-entity_metadata_nested_detail_0:entity_metadata_nested_detail Scale=11 Noise{Noise:entity_metadata_nested_noise Frequency=16}, Details_Details:entity_metadata_nested_detail Scale=4 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=15}]"));
	Expected.Add(TEXT("NSO_I_Cls"), TEXT("Value=0 Detail{EntityMetaDataTests-entity_metadata_nested_detail_alt_0:entity_metadata_nested_detail_alt Tint=6 Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}} Details[EntityMetaDataTests-entity_metadata_nested_detail_0:entity_metadata_nested_detail Scale=11 Noise{Noise:entity_metadata_nested_noise Frequency=16}, Details_Details:entity_metadata_nested_detail Scale=4 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=15}]"));
	Expected.Add(TEXT("NSO_I_New"), TEXT("Value=0 Detail{EntityMetaDataTests-entity_metadata_nested_detail_0:entity_metadata_nested_detail Scale=21 Noise{Noise:entity_metadata_nested_noise Frequency=16}} Details[EntityMetaDataTests-entity_metadata_nested_detail_0:entity_metadata_nested_detail Scale=21 Noise{Noise:entity_metadata_nested_noise Frequency=16}, Details_Details:entity_metadata_nested_detail Scale=4 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=15}]"));
	Expected.Add(TEXT("NSO_I_ElemEdit"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=13 Noise{Noise:entity_metadata_nested_noise Frequency=12}} Details[EntityMetaDataTests-entity_metadata_nested_detail_0:entity_metadata_nested_detail Scale=11 Noise{Noise:entity_metadata_nested_noise Frequency=16}, Details_Details:entity_metadata_nested_detail Scale=4 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=7 Noise{Noise:entity_metadata_nested_noise Frequency=15}]"));
	Expected.Add(TEXT("NSO_I_ElemD3"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=13 Noise{Noise:entity_metadata_nested_noise Frequency=12}} Details[EntityMetaDataTests-entity_metadata_nested_detail_0:entity_metadata_nested_detail Scale=11 Noise{Noise:entity_metadata_nested_noise Frequency=16}, Details_Details:entity_metadata_nested_detail Scale=4 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=9}]"));
	Expected.Add(TEXT("NSO_I_Add"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=13 Noise{Noise:entity_metadata_nested_noise Frequency=12}} Details[Details_Details:entity_metadata_nested_detail Scale=4 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=15}, EntityMetaDataTests-entity_metadata_nested_detail_0:entity_metadata_nested_detail Scale=8 Noise{Noise:entity_metadata_nested_noise Frequency=16}]"));
	Expected.Add(TEXT("NSO_I_Remove"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=13 Noise{Noise:entity_metadata_nested_noise Frequency=12}} Details[Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=15}]"));
	Expected.Add(TEXT("NSO_P2_Ctrl"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=5 Noise{Noise:entity_metadata_nested_noise Frequency=12}} Details[Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=15}]"));
	Expected.Add(TEXT("NSO_P2_Elem"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=5 Noise{Noise:entity_metadata_nested_noise Frequency=12}} Details[Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=19}]"));
	Expected.Add(TEXT("NSO_P2_Add"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=5 Noise{Noise:entity_metadata_nested_noise Frequency=12}} Details[Details_1_Details:entity_metadata_nested_detail Scale=14 Noise{Noise:entity_metadata_nested_noise Frequency=15}, EntityMetaDataTests-entity_metadata_nested_detail_0:entity_metadata_nested_detail Scale=20 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_C_Cls"), TEXT("Value=0 Detail{EntityMetaDataTests-entity_metadata_nested_detail_alt_0:entity_metadata_nested_detail_alt Tint=6 Scale=18 Noise{Noise:entity_metadata_nested_noise Frequency=1}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	// The instance's own object and the prefab's later element of its name are one object, the instance's, whichever of the instance's
	// object and its holder the package exports first (NSO_I_New: the object first; NSO_Z_New: the holder first)
	Expected.Add(TEXT("NSO_Z_Ctrl"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}} Details[EntityMetaDataTests-entity_metadata_nested_zdetail_0:entity_metadata_nested_zdetail Weight=3 Scale=23 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_Z_New"), TEXT("Value=0 Detail{EntityMetaDataTests-entity_metadata_nested_zdetail_0:entity_metadata_nested_zdetail Weight=2 Scale=22 Noise{Noise:entity_metadata_nested_noise Frequency=1}} Details[EntityMetaDataTests-entity_metadata_nested_zdetail_0:entity_metadata_nested_zdetail Weight=2 Scale=22 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_C_D2"), TEXT("Value=0 Detail{EntityMetaDataTests-entity_metadata_nested_detail_alt_0:entity_metadata_nested_detail_alt Tint=17 Scale=18 Noise{Noise:entity_metadata_nested_noise Frequency=1}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	// The renamed fields: without a redirect every saved value is dropped; with one, only an instance that saved its list whole keeps
	// its old-named elements, which take the prefab's orphaned old-named objects as templates
	const bool bRedirect = InRenameMode == TEXT("redirect");
	Expected.Add(TEXT("NSO_N_Ctrl"), TEXT("One{One:entity_metadata_nested_rename_part Scale=1} Items[Items_Items:entity_metadata_nested_rename_part Scale=1, Items_1_Items:entity_metadata_nested_rename_part Scale=1]"));
	Expected.Add(TEXT("NSO_N_Elem"), TEXT("One{One:entity_metadata_nested_rename_part Scale=1} Items[Items_Items:entity_metadata_nested_rename_part Scale=1, Items_1_Items:entity_metadata_nested_rename_part Scale=1]"));
	Expected.Add(TEXT("NSO_N_Add"), bRedirect ? TEXT("One{One:entity_metadata_nested_rename_part Scale=1} Items[Parts_Parts:entity_metadata_nested_rename_part Scale=2, Parts_1_Parts:entity_metadata_nested_rename_part Scale=1, EntityMetaDataNestedRename-entity_metadata_nested_rename_part_0:entity_metadata_nested_rename_part Scale=8]") : TEXT("One{One:entity_metadata_nested_rename_part Scale=1} Items[Items_Items:entity_metadata_nested_rename_part Scale=1, Items_1_Items:entity_metadata_nested_rename_part Scale=1]"));
	Expected.Add(TEXT("NSO_N_Single"), TEXT("One{One:entity_metadata_nested_rename_part Scale=1} Items[Items_Items:entity_metadata_nested_rename_part Scale=1, Items_1_Items:entity_metadata_nested_rename_part Scale=1]"));
	// PS replaced Detail under its name with an entity_metadata_nested_detail_alt: compiling PS instanced it again from the class default, an
	// entity_metadata_nested_detail of that name, with the replacement's Scale copied by name
	Expected.Add(TEXT("NSO_S_Ctrl"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=18 Noise{Noise:entity_metadata_nested_noise Frequency=1}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_S_D2"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=10 Noise{Noise:entity_metadata_nested_noise Frequency=1}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_S_D3"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=18 Noise{Noise:entity_metadata_nested_noise Frequency=5}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	// PL replaced Detail.Noise with an entity_metadata_nested_noise_sub of another name: an instance's Detail is instanced from PL's, its Noise from
	// PL's entity_metadata_nested_noise_sub (not from entity_metadata_nested_detail's class default's Noise), and the instance's values saved under
	// it reach it
	Expected.Add(TEXT("NSO_L_Ctrl"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=1 Noise{EntityMetaDataTests-entity_metadata_nested_noise_sub_0:entity_metadata_nested_noise_sub Grain=4 Frequency=1}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_L_D3"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=1 Noise{EntityMetaDataTests-entity_metadata_nested_noise_sub_0:entity_metadata_nested_noise_sub Grain=4 Frequency=5}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	// A holder whose class changed under its name: a derived prefab's values are read over the new class by name, Detail included, of the
	// new class's class (NSO_R_ModAlt, NSO_R_AddAlt: an entity_metadata_nested_detail_alt); an instance's are dropped with its holder
	Expected.Add(TEXT("NSO_R_Mod"), TEXT("Value=3 Detail{Detail:entity_metadata_nested_detail Scale=10 Noise{Noise:entity_metadata_nested_noise Frequency=5}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_R_ModAlt"), TEXT("Value=3 Detail{Detail:entity_metadata_nested_detail_alt Tint=0 Scale=10 Noise{Noise:entity_metadata_nested_noise Frequency=5}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_R_Add"), TEXT("Value=3 Detail{Detail:entity_metadata_nested_detail Scale=10 Noise{Noise:entity_metadata_nested_noise Frequency=5}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_R_AddAlt"), TEXT("Value=3 Detail{Detail:entity_metadata_nested_detail_alt Tint=0 Scale=10 Noise{Noise:entity_metadata_nested_noise Frequency=5}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_R1_D2"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_R2_Ctrl"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail_alt Tint=0 Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	Expected.Add(TEXT("NSO_R2_D2"), TEXT("Value=0 Detail{Detail:entity_metadata_nested_detail_alt Tint=0 Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}} Details[Details_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}, Details_1_Details:entity_metadata_nested_detail Scale=1 Noise{Noise:entity_metadata_nested_noise Frequency=1}]"));
	// The holder class's default for Swap changed class under the same object name: an instance keeps the class its package saved its
	// object with, and its values (KEB_InstanceSubObjectKeepsSavedClass)
	Expected.Add(TEXT("NSO_W_Ctrl"), TEXT("Swap{Swap:entity_metadata_nested_rename_part Scale=1}"));
	Expected.Add(TEXT("NSO_W_Edit"), TEXT("Swap{Swap:entity_metadata_nested_rename_part Scale=9}"));
	// The same with the instance inside a prefab's package (PWN's children), measured (see KEB_InstanceSubObjectKeepsSavedClass in the catalog):
	// every instance keeps the class its package saved Swap with, whether its level changed the child (NSO_WN_Inst/NSO_WN_Ctrl) or not (the others:
	// the package still exports the child's objects), while PWN itself, compiled on load, holds an entity_metadata_nested_rename_part_alt
	Expected.Add(TEXT("NSO_WN_Root/NSO_WN_Edit"), TEXT("Swap{Swap:entity_metadata_nested_rename_part Scale=9}"));
	Expected.Add(TEXT("NSO_WN_Root/NSO_WN_Ctrl"), TEXT("Swap{Swap:entity_metadata_nested_rename_part Scale=1}"));
	Expected.Add(TEXT("NSO_WN_Inst/NSO_WN_Edit"), TEXT("Swap{Swap:entity_metadata_nested_rename_part Scale=9}"));
	Expected.Add(TEXT("NSO_WN_Inst/NSO_WN_Ctrl"), TEXT("Swap{Swap:entity_metadata_nested_rename_part Scale=7}"));
	return Expected;
}

/**
 * The header entry of a component's single subobject field at FieldName (the field's Verse path: Detail, Detail.Noise) in a saved
 * record, and the entry's written operation.
 */
struct FFieldEntry
{
	bool bFound = false;
	bool bValuesOnly = false;
	EOverriddenPropertyOperation Operation = EOverriddenPropertyOperation::None;
	FString ObjectPath;
	/** What the lookup found before it stopped, printed with the result so a failure can be diagnosed from the log; empty when bFound. */
	FString Diagnostics;
};

/**
 * FFieldEntry of the field InFieldName of the component InComponentName in the record InEntity's package saved for InEntity, as the world
 * metadata holds that record (decoded over the components of InEntity's archetype, as loading pairs them).
 */
static FFieldEntry FindSavedFieldEntry(const UE::EntityMetaData::FEntityMetaDataStore& InStore, const verse::entity& InEntity, FName InComponentName, FName InFieldName)
{
	using namespace UE::EntityMetaData::Generated;
	FFieldEntry Out;
	const UE::EntityMetaData::FEntityMetaDataId Id = InStore.FindEntity(FSoftObjectPath(&InEntity));
	const FEntityMetaDataSavedRecord* LevelRecord = Id.IsSet() ? InStore.FindMetadata<FEntityMetaDataSavedRecord>(Id) : nullptr;
	if (LevelRecord == nullptr)
	{
		TArray<FString> Paths;
		InStore.ForEachEntity([&InStore, &Paths](UE::EntityMetaData::FEntityMetaDataId Each) { Paths.Add(InStore.GetEntityPath(Each).ToString()); });
		Out.Diagnostics = FString::Printf(TEXT("no record of '%s' (%s in the store; its entities: %s)"), *FSoftObjectPath(&InEntity).ToString(), Id.IsSet() ? TEXT("an entity") : TEXT("no entity"), *FString::Join(Paths, TEXT(", ")));
		return Out;
	}
	TArray<FName> ArchetypeNames;
	if (const verse::entity* Archetype = Cast<verse::entity>(InEntity.GetArchetype()))
	{
		for (TNonNullPtr<verse::component> Component : Archetype->GetComponents())
		{
			ArchetypeNames.Add(Component->GetFName());
		}
	}
	FEntityMetaDataSavedComponentLevelMap Map;
	TMap<FName, EOverriddenPropertyOperation> Operations;
	const FEntityMetaDataSavedComponentLevel* Entry = Record::DecodeComponentsDelta(*LevelRecord, ArchetypeNames, Map, Operations) ? Map.Components.Find(InComponentName) : nullptr;
	if (Entry == nullptr || Entry->Header.IsEmpty())
	{
		Out.Diagnostics = FString::Printf(TEXT("components [%s], %s"), *FString::JoinBy(Map.Components, TEXT(" "), [](const TPair<FName, FEntityMetaDataSavedComponentLevel>& Pair) { return Pair.Key.ToString(); }), Entry == nullptr ? TEXT("no entry of the component") : TEXT("its header is empty"));
		return Out;
	}
	FInstancedStruct Header(GetHeaderStruct());
	const FInstancedStruct Empty(GetHeaderStruct());
	FOverriddenPropertySet Overrides;
	const Record::FRecordTables Tables(LevelRecord->NameTable, LevelRecord->AssetPathTable);
	if (!Record::DecodeStructDelta(*GetHeaderStruct(), Empty.GetMemory(), Entry->Header.Bytes, Tables, Header.GetMutableMemory(), Overrides))
	{
		Out.Diagnostics = TEXT("the header bytes could not be decoded");
		return Out;
	}
	const FMapProperty* SubObjectsProperty = CastField<FMapProperty>(FEntityMetaDataSavedComponentHeader::StaticStruct()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(FEntityMetaDataSavedComponentHeader, SubObjects)));
	const FOverriddenPropertyNode* MapNode = Overrides.GetRootOverriddenPropertyNode().FindNode(FOverriddenPropertyNodeID(SubObjectsProperty));
	for (const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair : Header.Get<FEntityMetaDataSavedComponentHeader>().SubObjects)
	{
		TArray<FString> Segments;
		Pair.Key.ToString().ParseIntoArray(Segments, TEXT("."));
		if (FString::JoinBy(Segments, TEXT("."), [](const FString& Segment) { return ::Verse::Names::UEPropToVerseFName(FName(*Segment)).ToString(); }) != InFieldName.ToString())
		{
			continue;
		}
		FEntityMetaDataRecordPath Key = Pair.Key;
		const FOverriddenPropertyNode* KeyNode = MapNode != nullptr ? MapNode->FindNode(FOverriddenPropertyNodeID::FromMapKey(SubObjectsProperty->KeyProp, &Key)) : nullptr;
		Out.bFound = true;
		Out.bValuesOnly = Pair.Value.bValuesOnly;
		Out.Operation = KeyNode != nullptr ? KeyNode->GetOperation() : EOverriddenPropertyOperation::None;
		Out.ObjectPath = FString::JoinBy(Pair.Value.SubObjectNameChain, TEXT("."), [](FName Name) { return UE::EntityMetaData::Tests::Utils::UEObjectNameToVerseName(Name.ToString()); });
	}
	if (!Out.bFound)
	{
		Out.Diagnostics = FString::Printf(TEXT("no entry of %s among the header entries [%s]"), *InFieldName.ToString(), *FString::JoinBy(Header.Get<FEntityMetaDataSavedComponentHeader>().SubObjects, TEXT(" "), [](const TPair<FEntityMetaDataRecordPath, FEntityMetaDataSavedComponentSubObjectEntry>& Pair) { return Pair.Key.ToString(); }));
	}
	return Out;
}

static const TCHAR* LexOperation(EOverriddenPropertyOperation InOperation)
{
	switch (InOperation)
	{
	case EOverriddenPropertyOperation::None: return TEXT("None");
	case EOverriddenPropertyOperation::Modified: return TEXT("Modified");
	case EOverriddenPropertyOperation::Replace: return TEXT("Replace");
	case EOverriddenPropertyOperation::Add: return TEXT("Add");
	case EOverriddenPropertyOperation::Remove: return TEXT("Remove");
	default: return TEXT("Other");
	}
}

} // namespace UE::EntityMetaData::Tests::NestedSubObjects

/**
 * Nested subobjects of a Verse component, metadata against loading: values at depth 2 and 3, a replaced subobject class, arrays of
 * subobjects (elements edited, added, removed, at an instance and at a derived prefab), later upstream changes, name collisions, a
 * renamed field, a holder whose class changes under its name, and a subobject whose class default changes class under its name.
 *
 * Runs its steps Write, Author, Mutate, Rename, Check (rename mode none) and Check (rename mode redirect) in one session in
 * VersePrototypes, each started as a new editor process would: the session reset between two steps
 * (UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep) and a Verse build after Write and Rename. Test types:
 * entity_metadata_nested_types.verse (permanent) and entity_metadata_nested_rename_types.verse (written by Write and Rename, deleted at the end).
 *
 * Names used in the steps: H is the holder component each prefab adds (an entity_metadata_nested_holder_component unless a step says otherwise), with
 * a subobject field Detail (an entity_metadata_nested_detail, whose own subobject field Noise holds an entity_metadata_nested_noise) and an array of
 * subobjects Details. P, P2, PC and the other two-to-four letter names are prefabs, each introduced in the Author step. The map's instances are named
 * NSO_<prefab>_<edit> (InstanceSpecs lists the prefab of each).
 *
 * - Write: entity_metadata_nested_rename_types.verse with the fields Part and Parts (of the rename holder
 *   entity_metadata_nested_rename_holder_component), and the swap holder whose field Swap holds an entity_metadata_nested_rename_part.
 * - Author:
 *   - P, a prefab whose root is a plain entity, adds H (Detail.Scale 2, Detail.Noise.Frequency 3, Details[0].Scale 4);
 *   - P2, derived from P, removes Details[0] and sets Detail.Scale 5;
 *   - PC, PZ and PS add H without edits;
 *   - PN adds the rename holder (Part.Scale 3, Parts[0].Scale 2); PW adds the swap holder as H;
 *   - PR and PR2 add H; PRD and PR2D, derived from PR and PR2, set H's Value 3, Detail.Scale 10 and Detail.Noise.Frequency 5;
 *   - PT and PT2 have no H; PTD and PT2D, derived from PT and PT2, add H and make the same edits;
 *   - PL adds H and replaces H's Detail.Noise with an entity_metadata_nested_noise_sub (Grain 4), an object of another name and class than the one
 *     entity_metadata_nested_detail's class default holds;
 *   - the map's instances each make one edit: NSO_Z_New replaces Detail with an entity_metadata_nested_zdetail (Scale 22, Weight 2); NSO_S_D2,
 *     NSO_R1_D2 and NSO_R2_D2 set Detail.Scale 10; NSO_S_D3 and NSO_L_D3 set Detail.Noise.Frequency 5; NSO_W_Edit sets Swap.Scale 9;
 *   - NSO_N_Plain and NSO_W_Plain, plain entities of the map with a holder of their own (the rename holder, Part.Scale 3; the swap holder,
 *     Swap.Scale 4), saved whole;
 *   - PWN, made from a map root whose children NSO_WN_Edit (Swap.Scale 9) and NSO_WN_Ctrl are instances of PW, so the children are saved
 *     inside PWN's package; the map places PWN twice (NSO_WN_Root, the root replaced by an instance of PWN, and NSO_WN_Inst, whose
 *     NSO_WN_Ctrl sets Swap.Scale 7).
 * - Mutate:
 *   - P edits Detail.Scale 13, Detail.Noise.Frequency 12, Details[1].Scale 14, Details[1].Noise.Frequency 15, then inserts an element at
 *     the front of Details (Scale 11, Noise.Frequency 16);
 *   - PC replaces Detail with an entity_metadata_nested_detail_alt (Tint 17, Scale 18);
 *   - PZ inserts an entity_metadata_nested_zdetail at the front of Details (Scale 23, Weight 3), named as NSO_Z_New's Detail object (names are per
 *     class under an outer). The entity_metadata_nested_zdetail class name sorts after the holder's, while the class name of NSO_I_New's object sorts
 *     before (KEB_SameNameSubObjectsShareOneObject: which of the two objects loading post-loads first);
 *   - PS replaces Detail with an entity_metadata_nested_detail_alt under the replaced object's name (Tint 17, Scale 18);
 *   - PR and PT replace or add H as an entity_metadata_nested_holder_b_component (whose Detail is an entity_metadata_nested_detail); PR2 and PT2 as
 *     an entity_metadata_nested_holder_c_component (whose Detail is an entity_metadata_nested_detail_alt of the same object name); the derived
 *     prefabs are not loaded.
 * - Rename: entity_metadata_nested_rename_types.verse with the fields renamed One and Items, and Swap holding an
 *   entity_metadata_nested_rename_part_alt by default (same object name).
 * - Check: loads the map and logs every instance's holder (and each prefab's, compared with the metadata of the prefab's own level); in
 *   rename mode redirect, Check first registers property redirects from the old field names.
 * - Resave, then ResaveCheck: the map saved again (NSO_W_Ctrl and NSO_W_Edit dirtied), once as it is and once after PW is compiled with the map open.
 *   The package still saves the Swap of NSO_W_Ctrl and NSO_W_Edit as an entity_metadata_nested_rename_part, loading still gives an
 *   entity_metadata_nested_rename_part (Scale 1 and 9), and the metadata agrees (the re-save canary of KEB_InstanceSubObjectKeepsSavedClass; after
 *   the compile only the agreement is asserted, the rest is logged).
 *
 * Content lives in a folder of its own per run (FScopedTestContentFolder), deleted at the end; the Verse file in the VerseContent plugin.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataNestedSubObjectsTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.NestedSubObjects", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataNestedSubObjectsTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::NestedSubObjects;
	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, UE::EntityMetaData::Tests::Utils::TestContentPlugin, TEXT("the nested subobject test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}

	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS_WITH(/*bOneFilePerEntity*/ true, /*bVerseMaterialsWithoutRendering*/ false);
	// The test components' rules, registered by the first step that records (RegisterRules) and removed when the test returns, once the
	// content folder is deleted and the closing Verse build has run
	TArray<UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules> TestRules;
	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("NestedSubObjects"));
	TGuardValue<FString> ProbeFolderGuard(GProbeFolder, TestContent.GetPackagePath());
	// Mutate changes the class of PR's, PR2's, PT's and PT2's holder H under its name: loading the derived prefabs PRD and PR2D then logs
	// that their import of H resolved to an object of a different class. PR2D and PT2D and their instances NSO_R_ModAlt and NSO_R_AddAlt,
	// whose saved values edit a Detail that is now of another class under the same name, are reported not usable (NotRepresentable), and so
	// are the children of the PWN instances that read their record from PWN. Every load and every compose that reads them across the steps
	// logs them again, so any number is accepted
	AddExpectedMessagePlain(TEXT("Resolved import with name 'H' from"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	AddExpectedMessagePlain(TEXT("is not usable: NotRepresentable"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
	// The names the rename cases' fields had before the rename, as UE property names and the holder class path: set by Author, read by Check
	FString OldFieldNames;

	const auto RunStep = [&](const FString& Step, const FString& RenameMode) -> bool
	{
		if (Step == TEXT("Write") || Step == TEXT("Rename"))
		{
			const bool bRenamed = Step == TEXT("Rename");
			UTEST_TRUE("Rename types written", FFileHelper::SaveStringToFile(RenameVerseSource(bRenamed ? TEXT("One") : TEXT("Part"), bRenamed ? TEXT("Items") : TEXT("Parts"), bRenamed ? TEXT("entity_metadata_nested_rename_part_alt") : RenamePartClassName), *RenameVerseFile()));
			return true;
		}

		RegisterRules(TestRules);
		UClass* HolderClass = FindLiveClass(HolderClassName);
		UClass* DetailClass = FindLiveClass(DetailClassName);
		UClass* DetailAltClass = FindLiveClass(DetailAltClassName);
		UClass* ZDetailClass = FindLiveClass(ZDetailClassName);
		UClass* NoiseSubClass = FindLiveClass(NoiseSubClassName);
		UClass* RenameHolderClass = FindLiveClass(RenameHolderClassName);
		UClass* RenamePartClass = FindLiveClass(RenamePartClassName);
		UClass* HolderBClass = FindLiveClass(HolderBClassName);
		UClass* HolderCClass = FindLiveClass(HolderCClassName);
		UClass* SwapHolderClass = FindLiveClass(SwapHolderClassName);
		UTEST_NOT_NULL("Test class found: holder", HolderClass);
		UTEST_NOT_NULL("Test class found: detail", DetailClass);
		UTEST_NOT_NULL("Test class found: detail alt", DetailAltClass);
		UTEST_NOT_NULL("Test class found: z detail", ZDetailClass);
		UTEST_NOT_NULL("Test class found: noise sub", NoiseSubClass);
		UTEST_NOT_NULL("Test class found: rename holder", RenameHolderClass);
		UTEST_NOT_NULL("Test class found: rename part", RenamePartClass);
		UTEST_NOT_NULL("Test class found: holder B", HolderBClass);
		UTEST_NOT_NULL("Test class found: holder C", HolderCClass);
		UTEST_NOT_NULL("Test class found: swap holder", SwapHolderClass);
		const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPackage(), FPackageName::GetMapPackageExtension());

		if (Step == TEXT("Author"))
		{
			LogFieldFlags(*HolderClass);
			LogFieldFlags(*DetailClass);
			LogFieldFlags(*ZDetailClass);
			LogFieldFlags(*RenameHolderClass);
			const FProperty* PartField = FindByVerseName(RenameHolderClass, "Part");
			const FProperty* PartsField = FindByVerseName(RenameHolderClass, "Parts");
			UTEST_NOT_NULL("Rename holder field Part", PartField);
			UTEST_NOT_NULL("Rename holder field Parts", PartsField);
			OldFieldNames = FString::Printf(TEXT("%s %s %s"), *PartField->GetName(), *PartsField->GetName(), *RenameHolderClass->GetPathName());

			TMap<FString, UEntityPrefab*> Prefabs;
			auto MakePrefab = [&](const TCHAR* Key, UClass* Parent, UClass* AddedHolder) -> verse::component*
			{
				UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(Parent), FPackageName::GetShortName(PrefabPackage(Key)), PrefabPackage(Key));
				if (Prefab == nullptr)
				{
					return nullptr;
				}
				Prefabs.Add(Key, Prefab);
				return AddedHolder != nullptr ? AddComponentNamed(AddedHolder, HolderComponentName, *PrefabRootOf(Prefab)) : HolderOf(Prefab);
			};
			auto Save = [&](const TCHAR* Key)
			{
				const bool bSaved = SavePrefab(*Prefabs[Key]);
				UE_LOGF(LogTemp, Display, "[NestedSubObjects] author %ls: %ls", Key, *DescribeHolder(HolderOf(Prefabs[Key])));
				return bSaved;
			};

			verse::component* P = MakePrefab(TEXT("P"), verse::entity::StaticClass(), HolderClass);
			UTEST_NOT_NULL("P adds H", P);
			UObject* PDetail = GetObjectField(*P, "Detail");
			UObject* PNoise = PDetail != nullptr ? GetObjectField(*PDetail, "Noise") : nullptr;
			UObject* PFirstDetail = FindElement(*P, "Details", 0);
			UTEST_NOT_NULL("P's H has Detail", PDetail);
			UTEST_NOT_NULL("P's H has Detail.Noise", PNoise);
			UTEST_NOT_NULL("P's H has Details[0]", PFirstDetail);
			SetDouble("Scale", 2.0, *PDetail);
			SetDouble("Frequency", 3.0, *PNoise);
			SetDouble("Scale", 4.0, *PFirstDetail);
			UTEST_TRUE("P saved", Save(TEXT("P")));

			verse::component* P2 = MakePrefab(TEXT("P2"), Prefabs[TEXT("P")]->GeneratedClass, nullptr);
			UTEST_NOT_NULL("P2 has H", P2);
			RemoveElement("Details", 0, *P2);
			SetDouble("Scale", 5.0, *GetObjectField(*P2, "Detail"));
			UTEST_TRUE("P2 saved", Save(TEXT("P2")));

			UTEST_NOT_NULL("PC adds H", MakePrefab(TEXT("PC"), verse::entity::StaticClass(), HolderClass));
			UTEST_TRUE("PC saved", Save(TEXT("PC")));

			verse::component* PN = MakePrefab(TEXT("PN"), verse::entity::StaticClass(), RenameHolderClass);
			UTEST_NOT_NULL("PN adds the rename holder", PN);
			UObject* PNPart = GetObjectField(*PN, "Part");
			UObject* PNFirstPart = FindElement(*PN, "Parts", 0);
			UTEST_NOT_NULL("PN's rename holder has Part", PNPart);
			UTEST_NOT_NULL("PN's rename holder has Parts[0]", PNFirstPart);
			SetDouble("Scale", 3.0, *PNPart);
			SetDouble("Scale", 2.0, *PNFirstPart);
			UTEST_TRUE("PN saved", Save(TEXT("PN")));

			UTEST_NOT_NULL("PW adds the swap holder", MakePrefab(TEXT("PW"), verse::entity::StaticClass(), SwapHolderClass));
			UTEST_TRUE("PW saved", Save(TEXT("PW")));

			UTEST_NOT_NULL("PZ adds H", MakePrefab(TEXT("PZ"), verse::entity::StaticClass(), HolderClass));
			UTEST_TRUE("PZ saved", Save(TEXT("PZ")));

			UTEST_NOT_NULL("PS adds H", MakePrefab(TEXT("PS"), verse::entity::StaticClass(), HolderClass));
			UTEST_TRUE("PS saved", Save(TEXT("PS")));

			// PL replaces Detail.Noise with an entity_metadata_nested_noise_sub (a new object of its own name, Grain 4)
			verse::component* PL = MakePrefab(TEXT("PL"), verse::entity::StaticClass(), HolderClass);
			UTEST_NOT_NULL("PL adds H", PL);
			SetDouble("Grain", 4.0, *ReplaceObjectField("Noise", NoiseSubClass, *GetObjectField(*PL, "Detail")));
			UTEST_TRUE("PL saved", Save(TEXT("PL")));

			// A derived prefab's values on the holder: Value 3, Detail.Scale 10, Detail.Noise.Frequency 5
			auto EditDerived = [](verse::component& Holder)
			{
				SetDouble("Value", 3.0, Holder);
				SetDouble("Scale", 10.0, *GetObjectField(Holder, "Detail"));
				SetDouble("Frequency", 5.0, *GetObjectField(*GetObjectField(Holder, "Detail"), "Noise"));
			};
			// PR and PR2 add H, their derived prefabs edit it (their holder's class changes later); PT and PT2 have no H, their derived
			// prefabs add one and edit it (the base takes the name later)
			for (const TPair<const TCHAR*, const TCHAR*>& Chain : { TPair<const TCHAR*, const TCHAR*>(TEXT("PR"), TEXT("PRD")), TPair<const TCHAR*, const TCHAR*>(TEXT("PR2"), TEXT("PR2D")) })
			{
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds H"), Chain.Key), MakePrefab(Chain.Key, verse::entity::StaticClass(), HolderClass));
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), Chain.Key), Save(Chain.Key));
				verse::component* Derived = MakePrefab(Chain.Value, Prefabs[Chain.Key]->GeneratedClass, nullptr);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s has H"), Chain.Value), Derived);
				EditDerived(*Derived);
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), Chain.Value), Save(Chain.Value));
			}
			for (const TPair<const TCHAR*, const TCHAR*>& Chain : { TPair<const TCHAR*, const TCHAR*>(TEXT("PT"), TEXT("PTD")), TPair<const TCHAR*, const TCHAR*>(TEXT("PT2"), TEXT("PT2D")) })
			{
				MakePrefab(Chain.Key, verse::entity::StaticClass(), nullptr);
				UTEST_TRUE(*FString::Printf(TEXT("%s made"), Chain.Key), Prefabs.Contains(Chain.Key));
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), Chain.Key), Save(Chain.Key));
				verse::component* Derived = MakePrefab(Chain.Value, Prefabs[Chain.Key]->GeneratedClass, HolderClass);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds H"), Chain.Value), Derived);
				EditDerived(*Derived);
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), Chain.Value), Save(Chain.Value));
			}

			UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
			UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPackage()));
			World = GEditor->GetEditorWorldContext().World();
			verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
			for (const TPair<const TCHAR*, const TCHAR*>& Spec : InstanceSpecs())
			{
				verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Prefabs[Spec.Value]->GeneratedClass)).SetEntityName(Spec.Key));
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s placed"), Spec.Key), Instance);
			}
			UTEST_TRUE("Map saved (instances)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
			World = GEditor->GetEditorWorldContext().World();
			TMap<FString, verse::component*> Holders;
			for (const TPair<const TCHAR*, const TCHAR*>& Spec : InstanceSpecs())
			{
				verse::entity* Instance = FindLevelChild(*World, Spec.Key);
				verse::component* Holder = Instance != nullptr ? FindComponentNamed(*Instance, HolderComponentName) : nullptr;
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s has H"), Spec.Key), Holder);
				Holders.Add(Spec.Key, Holder);
			}
			SetDouble("Scale", 10.0, *GetObjectField(*Holders[TEXT("NSO_I_D2")], "Detail"));
			SetDouble("Frequency", 5.0, *GetObjectField(*GetObjectField(*Holders[TEXT("NSO_I_D3")], "Detail"), "Noise"));
			SetDouble("Tint", 6.0, *ReplaceObjectField("Detail", DetailAltClass, *Holders[TEXT("NSO_I_Cls")]));
			SetDouble("Scale", 21.0, *ReplaceObjectField("Detail", DetailClass, *Holders[TEXT("NSO_I_New")]));
			UObject* ElemEditDetail = FindElement(*Holders[TEXT("NSO_I_ElemEdit")], "Details", 1);
			UObject* ElemD3Detail = FindElement(*Holders[TEXT("NSO_I_ElemD3")], "Details", 1);
			UTEST_NOT_NULL("NSO_I_ElemEdit has Details[1]", ElemEditDetail);
			UTEST_NOT_NULL("NSO_I_ElemD3 has Details[1]", ElemD3Detail);
			UObject* ElemD3Noise = GetObjectField(*ElemD3Detail, "Noise");
			UTEST_NOT_NULL("NSO_I_ElemD3's Details[1] has Noise", ElemD3Noise);
			SetDouble("Scale", 7.0, *ElemEditDetail);
			SetDouble("Frequency", 9.0, *ElemD3Noise);
			SetDouble("Scale", 8.0, *InsertElement("Details", DetailClass, INDEX_NONE, *Holders[TEXT("NSO_I_Add")]));
			RemoveElement("Details", 0, *Holders[TEXT("NSO_I_Remove")]);
			SetDouble("Frequency", 19.0, *GetObjectField(*FindElement(*Holders[TEXT("NSO_P2_Elem")], "Details", 0), "Noise"));
			SetDouble("Scale", 20.0, *InsertElement("Details", DetailClass, INDEX_NONE, *Holders[TEXT("NSO_P2_Add")]));
			SetDouble("Tint", 6.0, *ReplaceObjectField("Detail", DetailAltClass, *Holders[TEXT("NSO_C_Cls")]));
			SetDouble("Scale", 10.0, *GetObjectField(*Holders[TEXT("NSO_C_D2")], "Detail"));
			SetDouble("Scale", 7.0, *FindElement(*Holders[TEXT("NSO_N_Elem")], "Parts", 1));
			SetDouble("Scale", 8.0, *InsertElement("Parts", RenamePartClass, INDEX_NONE, *Holders[TEXT("NSO_N_Add")]));
			SetDouble("Scale", 9.0, *GetObjectField(*Holders[TEXT("NSO_N_Single")], "Part"));
			SetDouble("Scale", 9.0, *GetObjectField(*Holders[TEXT("NSO_W_Edit")], "Swap"));
			{
				UObject* Own = ReplaceObjectField("Detail", ZDetailClass, *Holders[TEXT("NSO_Z_New")]);
				SetDouble("Scale", 22.0, *Own);
				SetDouble("Weight", 2.0, *Own);
			}
			SetDouble("Scale", 10.0, *GetObjectField(*Holders[TEXT("NSO_S_D2")], "Detail"));
			SetDouble("Scale", 10.0, *GetObjectField(*Holders[TEXT("NSO_R1_D2")], "Detail"));
			SetDouble("Scale", 10.0, *GetObjectField(*Holders[TEXT("NSO_R2_D2")], "Detail"));
			SetDouble("Frequency", 5.0, *GetObjectField(*GetObjectField(*Holders[TEXT("NSO_S_D3")], "Detail"), "Noise"));
			SetDouble("Frequency", 5.0, *GetObjectField(*GetObjectField(*Holders[TEXT("NSO_L_D3")], "Detail"), "Noise"));
			UTEST_TRUE("Instances' edits saved", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
			for (const TPair<const TCHAR*, const TCHAR*>& Spec : InstanceSpecs())
			{
				UE_LOGF(LogTemp, Display, "[NestedSubObjects] author %ls: %ls", Spec.Key, *DescribeHolder(Holders[Spec.Key]));
			}

			// Plain entities of the map (no prefab), each with a holder created at the map's level, which saves it whole
			{
				verse::entity* NPlain = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(PlainHolderEntities[0]));
				verse::component* NHolder = NPlain != nullptr ? AddComponentNamed(RenameHolderClass, HolderComponentName, *NPlain) : nullptr;
				UTEST_NOT_NULL("NSO_N_Plain has its holder", NHolder);
				SetDouble("Scale", 3.0, *GetObjectField(*NHolder, "Part"));
				verse::entity* WPlain = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(PlainHolderEntities[1]));
				verse::component* WHolder = WPlain != nullptr ? AddComponentNamed(SwapHolderClass, HolderComponentName, *WPlain) : nullptr;
				UTEST_NOT_NULL("NSO_W_Plain has its holder", WHolder);
				SetDouble("Scale", 4.0, *GetObjectField(*WHolder, "Swap"));
				UTEST_TRUE("Map saved (plain entities)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
				World = GEditor->GetEditorWorldContext().World();
				LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
				for (const TCHAR* Name : PlainHolderEntities)
				{
					const verse::entity* Plain = FindLevelChild(*World, Name);
					UE_LOGF(LogTemp, Display, "[NestedSubObjects] author %ls: %ls", Name, *DescribeHolder(Plain != nullptr ? FindComponentNamed(*Plain, HolderComponentName) : nullptr));
				}
			}

			// PWN: instances of PW as children of a prefab, saved inside PWN's package
			{
				UClass* PWClass = Prefabs[TEXT("PW")]->GeneratedClass;
				verse::entity* Root = UE::SceneGraphAPI::CreateEntity(LevelRoot, verse::entity::StaticClass(), FName(NestedSwapInstances[0]));
				UTEST_NOT_NULL("PWN's root created", Root);
				for (const TCHAR* ChildName : NestedSwapChildren)
				{
					const verse::entity* Child = UE::SceneGraphAPI::CreateEntity(Root, PWClass, FName(ChildName));
					UTEST_NOT_NULL(*FString::Printf(TEXT("%s placed in PWN's root"), ChildName), Child);
				}
				verse::entity* EditChild = FindChildNamed(*Root, NestedSwapChildren[0]);
				verse::component* EditHolder = EditChild != nullptr ? FindComponentNamed(*EditChild, HolderComponentName) : nullptr;
				UTEST_NOT_NULL("PWN's NSO_WN_Edit has H", EditHolder);
				SetDouble("Scale", 9.0, *GetObjectField(*EditHolder, "Swap"));
				UEntityPrefab* PWN = UE::SceneGraphUtil::CreateEmptyPrefab(*FPackageName::GetShortName(PrefabPackage(TEXT("PWN"))), PrefabPackage(TEXT("PWN")));
				UTEST_NOT_NULL("PWN created", PWN);
				UTEST_TRUE("PWN made from its root", UE::SceneGraphUtil::CreatePrefabFromEntity(Root, PWN) != nullptr);
				Prefabs.Add(TEXT("PWN"), PWN);
				UTEST_TRUE("PWN saved", SavePrefab(*PWN));
				World = GEditor->GetEditorWorldContext().World();
				LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
				const verse::entity* PlacedInst = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(PWN->GeneratedClass)).SetEntityName(NestedSwapInstances[1]));
				UTEST_NOT_NULL("NSO_WN_Inst placed", PlacedInst);
				UTEST_TRUE("Map saved (PWN instances)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
				World = GEditor->GetEditorWorldContext().World();
				verse::entity* Inst = FindLevelChild(*World, NestedSwapInstances[1]);
				verse::entity* InstCtrl = Inst != nullptr ? FindChildNamed(*Inst, NestedSwapChildren[1]) : nullptr;
				verse::component* InstHolder = InstCtrl != nullptr ? FindComponentNamed(*InstCtrl, HolderComponentName) : nullptr;
				UTEST_NOT_NULL("NSO_WN_Inst's NSO_WN_Ctrl has H", InstHolder);
				SetDouble("Scale", 7.0, *GetObjectField(*InstHolder, "Swap"));
				UTEST_TRUE("Map saved (PWN instance edit)", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
				World = GEditor->GetEditorWorldContext().World();
				for (const TCHAR* InstanceName : NestedSwapInstances)
				{
					const verse::entity* Instance = FindLevelChild(*World, InstanceName);
					UTEST_NOT_NULL(*FString::Printf(TEXT("%s is in the map"), InstanceName), Instance);
					for (const TCHAR* ChildName : NestedSwapChildren)
					{
						const verse::entity* Child = FindChildNamed(*Instance, ChildName);
						UE_LOGF(LogTemp, Display, "[NestedSubObjects] author %ls/%ls: %ls", InstanceName, ChildName, *DescribeHolder(Child != nullptr ? FindComponentNamed(*Child, HolderComponentName) : nullptr));
					}
				}
			}
			return true;
		}

		if (Step == TEXT("Mutate"))
		{
			UEntityPrefab* P = LoadPrefab(TEXT("P"));
			UEntityPrefab* PC = LoadPrefab(TEXT("PC"));
			UEntityPrefab* PZ = LoadPrefab(TEXT("PZ"));
			UTEST_TRUE("P, PC and PZ loaded", HolderOf(P) != nullptr && HolderOf(PC) != nullptr && HolderOf(PZ) != nullptr);
			{
				verse::component* Holder = HolderOf(P);
				UObject* Detail = GetObjectField(*Holder, "Detail");
				UTEST_NOT_NULL("P's Detail", Detail);
				UObject* DetailNoise = GetObjectField(*Detail, "Noise");
				UTEST_NOT_NULL("P's Detail.Noise", DetailNoise);
				SetDouble("Scale", 13.0, *Detail);
				SetDouble("Frequency", 12.0, *DetailNoise);
				UObject* Element = FindElement(*Holder, "Details", 1);
				UTEST_NOT_NULL("P's Details[1]", Element);
				UObject* ElementNoise = GetObjectField(*Element, "Noise");
				UTEST_NOT_NULL("P's Details[1].Noise", ElementNoise);
				SetDouble("Scale", 14.0, *Element);
				SetDouble("Frequency", 15.0, *ElementNoise);
				UObject* Inserted = InsertElement("Details", DetailClass, 0, *Holder);
				UTEST_NOT_NULL("The element inserted in P's Details", Inserted);
				UObject* InsertedNoise = GetObjectField(*Inserted, "Noise");
				UTEST_NOT_NULL("The inserted element's Noise", InsertedNoise);
				SetDouble("Scale", 11.0, *Inserted);
				SetDouble("Frequency", 16.0, *InsertedNoise);
				UTEST_TRUE("P saved", SavePrefab(*P));
				UE_LOGF(LogTemp, Display, "[NestedSubObjects] mutate P: %ls", *DescribeHolder(HolderOf(P)));
			}
			{
				UObject* Alt = ReplaceObjectField("Detail", DetailAltClass, *HolderOf(PC));
				SetDouble("Tint", 17.0, *Alt);
				SetDouble("Scale", 18.0, *Alt);
				UTEST_TRUE("PC saved", SavePrefab(*PC));
				UE_LOGF(LogTemp, Display, "[NestedSubObjects] mutate PC: %ls", *DescribeHolder(HolderOf(PC)));
			}
			{
				UObject* Inserted = InsertElement("Details", ZDetailClass, 0, *HolderOf(PZ));
				SetDouble("Scale", 23.0, *Inserted);
				SetDouble("Weight", 3.0, *Inserted);
				UTEST_TRUE("PZ saved", SavePrefab(*PZ));
				UE_LOGF(LogTemp, Display, "[NestedSubObjects] mutate PZ: %ls", *DescribeHolder(HolderOf(PZ)));
			}
			{
				// PS replaces Detail with an entity_metadata_nested_detail_alt under the replaced object's name (the old object moved out of the way
				// first): an instance's values saved for the old object then name an object of that name, of another class
				UEntityPrefab* PS = LoadPrefab(TEXT("PS"));
				verse::component* Holder = HolderOf(PS);
				UTEST_NOT_NULL("PS loaded", Holder);
				UObject* Old = GetObjectField(*Holder, "Detail");
				UTEST_NOT_NULL("PS has its Detail", Old);
				const FName DetailName = Old->GetFName();
				Old->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional);
				EObjectFlags Flags = Holder->GetMaskedFlags(RF_PropagateToSubObjects) | RF_ArchetypeObject;
				UObject* Alt = NewObject<UObject>(Holder, DetailAltClass, DetailName, Flags);
				UTEST_TRUE("PS's new Detail has the old one's name", Alt->GetFName() == DetailName);
				SetObjectField("Detail", Alt, *Holder);
				SetDouble("Tint", 17.0, *Alt);
				SetDouble("Scale", 18.0, *Alt);
				UTEST_TRUE("PS saved", SavePrefab(*PS));
				UE_LOGF(LogTemp, Display, "[NestedSubObjects] mutate PS: %ls", *DescribeHolder(HolderOf(PS)));
			}
			// PR / PR2 change their holder's class under its name; PT / PT2 add a holder of another class under the name their derived
			// prefabs added theirs. The derived prefabs are not loaded: they are read from their saved packages when the map loads.
			const TPair<const TCHAR*, UClass*> Reclassed[] = { { TEXT("PR"), HolderBClass }, { TEXT("PR2"), HolderCClass }, { TEXT("PT"), HolderBClass }, { TEXT("PT2"), HolderCClass } };
			for (const TPair<const TCHAR*, UClass*>& Change : Reclassed)
			{
				UEntityPrefab* Prefab = LoadPrefab(Change.Key);
				verse::entity* Root = PrefabRootOf(Prefab);
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s loaded"), Change.Key), Root);
				if (verse::component* Holder = HolderOf(Prefab))
				{
					UTEST_TRUE(*FString::Printf(TEXT("%s's holder destroyed"), Change.Key), UE::SceneGraphAPI::DestroyComponent(Root, Holder));
				}
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s adds H of class %s"), Change.Key, *ShortClassName(Change.Value)), AddComponentNamed(Change.Value, HolderComponentName, *Root));
				UTEST_TRUE(*FString::Printf(TEXT("%s saved"), Change.Key), SavePrefab(*Prefab));
				UE_LOGF(LogTemp, Display, "[NestedSubObjects] mutate %ls: %ls %ls", Change.Key, *ShortClassName(HolderOf(Prefab) != nullptr ? HolderOf(Prefab)->GetClass() : nullptr), *DescribeHolder(HolderOf(Prefab)));
			}
			return true;
		}

		// The re-save canary of KEB_InstanceSubObjectKeepsSavedClass: the map saved again keeps the class it saved NSO_W_Ctrl's and NSO_W_Edit's Swap
		// with (entity_metadata_nested_rename_part), although PW's Swap is an entity_metadata_nested_rename_part_alt since Rename. Mode "compile": PW
		// is compiled with the map open before the save, which shows whether reinstancing replaces the instances' objects
		const TCHAR* const ResavedEntities[] = { TEXT("NSO_W_Ctrl"), TEXT("NSO_W_Edit") };
		if (Step == TEXT("Resave"))
		{
			UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename);
			UTEST_NOT_NULL("Resave: the map loads", World);
			if (RenameMode == TEXT("compile"))
			{
				TMap<FString, FString> Before;
				for (const TCHAR* Name : ResavedEntities)
				{
					const verse::entity* Instance = FindLevelChild(*World, Name);
					Before.Add(Name, DescribeHolder(Instance != nullptr ? FindComponentNamed(*Instance, HolderComponentName) : nullptr));
				}
				UEntityPrefab* PW = LoadPrefab(TEXT("PW"));
				UTEST_NOT_NULL("Resave: PW loaded", PW);
				FKismetEditorUtilities::CompileBlueprint(PW, EBlueprintCompileOptions::SkipSave);
				World = GEditor->GetEditorWorldContext().World();
				for (const TCHAR* Name : ResavedEntities)
				{
					const verse::entity* Instance = FindLevelChild(*World, Name);
					const FString After = DescribeHolder(Instance != nullptr ? FindComponentNamed(*Instance, HolderComponentName) : nullptr);
					AddInfo(FString::Printf(TEXT("Resave, PW compiled with the map open: %s's holder %s before the compile, %s after (%s)."), Name, *Before[Name], *After, After == Before[Name] ? TEXT("unchanged") : TEXT("changed")));
				}
			}
			for (const TCHAR* Name : ResavedEntities)
			{
				const verse::entity* Instance = FindLevelChild(*World, Name);
				UTEST_NOT_NULL(*FString::Printf(TEXT("Resave: %s loads"), Name), Instance);
				Instance->MarkPackageDirty();
			}
			UTEST_TRUE("Resave: the map saved again", UE::EntityMetaData::Tests::Utils::SaveOwnedDirtyPackages({ ProbeFolder() }, /*bSaveMapPackages*/ true));
			return true;
		}
		if (Step == TEXT("ResaveCheck"))
		{
			using namespace UE::EntityMetaData;
			// The classes the saved packages name below each entity, and what the metadata reads, without loading the map
			TMap<FString, FEntityMetaDataExportClasses> ExportClasses;
			TMap<FString, FString> FromMetaData;
			UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
			UTEST_NOT_NULL("Resave check: class metadata", ClassMetaData);
			ClassMetaData->Reset();
			FScanOptions Options;
			Options.ClassProvider = ClassMetaData;
			FEntityMetaDataStore Store;
			UTEST_TRUE("Resave check: the map's metadata was read", ScanPackageMetaData(MapFilename, FName(*MapPackage()), Options, Store));
			Compose::ComposeDirtyEntities(ClassMetaData, Store);
			const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
			{
				const FString Name = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree->GetName(Entity)).ToString();
				if (!Name.StartsWith(TEXT("NSO_W_")) || !Tree->HasStoreEntity(Entity))
				{
					return;
				}
				const FEntityMetaDataId StoreEntityId = Tree->GetStoreEntityId(Entity);
				const FEntityMetaDataSavedRecord* LevelRecord = Store.FindMetadata<FEntityMetaDataSavedRecord>(StoreEntityId);
				const FEntityMetaDataExportClasses* RecordLess = Store.FindMetadata<FEntityMetaDataExportClasses>(StoreEntityId);
				ExportClasses.Add(Name, LevelRecord != nullptr ? LevelRecord->Decoded.ExportClasses.Get(FEntityMetaDataExportClasses()) : (RecordLess != nullptr ? *RecordLess : FEntityMetaDataExportClasses()));
				const UE::EntityMetaData::FMetaDataUseScope UseScope;
				const FEntityMetaDataComposedRecord* Record = Read::FindComposedRecord(*Tree, Entity);
				const FEntityMetaDataComposedComponent* Holder = Record != nullptr ? Record->Components.Find(HolderComponentName) : nullptr;
				FromMetaData.Add(Name, Holder != nullptr && Holder->Class != nullptr ? DescribeRecorded(*Holder, *Holder->Class, FEntityMetaDataRecordPath(), Holder->Payload.GetScriptStruct(), Holder->Payload.GetMemory()) : FString(TEXT("no holder")));
			});

			UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename);
			UTEST_NOT_NULL("Resave check: the map loads", World);
			const TMap<FString, FString> Expected = ExpectedLoading(TEXT("none"));
			const bool bPinned = RenameMode != TEXT("compile");
			for (const TCHAR* Name : ResavedEntities)
			{
				const verse::entity* Instance = FindLevelChild(*World, Name);
				const verse::component* Holder = Instance != nullptr ? FindComponentNamed(*Instance, HolderComponentName) : nullptr;
				const UObject* Swap = Holder != nullptr ? GetObjectField(*Holder, "Swap") : nullptr;
				if (!TestNotNull(*FString::Printf(TEXT("Resave check (%s): %s loads with its Swap"), *RenameMode, Name), Swap) || Holder == nullptr)
				{
					continue;
				}
				const FString FromLoading = DescribeObject(*Holder);
				const FEntityMetaDataExportClasses* Classes = ExportClasses.Find(Name);
				const FSoftClassPath* Saved = Classes != nullptr ? Classes->FindSubObjectExportClass(HolderComponentName, { Swap->GetFName() }) : nullptr;
				// The class the package saved, read as it is: deliberately not followed through class redirects
				const UClass* ExportClass = Saved != nullptr ? Saved->ResolveClass() : nullptr;
				AddInfo(FString::Printf(TEXT("Resave check (%s): %s loads %s; its package saved Swap as %s."), *RenameMode, Name, *FromLoading, Saved != nullptr ? *Saved->ToString() : TEXT("<no export>")));
				if (bPinned)
				{
					TestTrue(*FString::Printf(TEXT("Resave check: the package saved %s's Swap as an entity_metadata_nested_rename_part again"), Name), ExportClass == RenamePartClass);
					if (TestNotNull(*FString::Printf(TEXT("Resave check: %s's loading is pinned"), Name), Expected.Find(Name)))
					{
						TestEqual(*FString::Printf(TEXT("Resave check: %s Loading (pinned)"), Name), FromLoading, Expected[Name]);
					}
				}
				const FString* Observed = FromMetaData.Find(Name);
				if (TestNotNull(*FString::Printf(TEXT("Resave check (%s): metadata lists %s"), *RenameMode, Name), Observed))
				{
					TestEqual(*FString::Printf(TEXT("Resave check (%s): %s metadata agrees with loading"), *RenameMode, Name), *Observed, FromLoading);
				}
			}
			return true;
		}

		if (Step != TEXT("Check"))
		{
			AddError(FString::Printf(TEXT("Unknown step '%s' (Write, Author, Mutate, Rename, Check, Resave or ResaveCheck)."), *Step));
			return false;
		}

		TArray<FCoreRedirect> Redirects;
		if (RenameMode == TEXT("redirect"))
		{
			TArray<FString> OldNames;
			UTEST_TRUE("Old field names kept by Author", OldFieldNames.ParseIntoArrayWS(OldNames) == 3);
			const FProperty* OneField = FindByVerseName(RenameHolderClass, "One");
			const FProperty* ItemsField = FindByVerseName(RenameHolderClass, "Items");
			UTEST_NOT_NULL("Renamed field One", OneField);
			UTEST_NOT_NULL("Renamed field Items", ItemsField);
			const FString Owner = RenameHolderClass->GetPathName();
			Redirects.Emplace(ECoreRedirectFlags::Type_Property, Owner + TEXT(":") + OldNames[0], Owner + TEXT(":") + OneField->GetName());
			Redirects.Emplace(ECoreRedirectFlags::Type_Property, Owner + TEXT(":") + OldNames[1], Owner + TEXT(":") + ItemsField->GetName());
			FCoreRedirects::AddRedirectList(Redirects, TEXT("EntityMetaDataNestedSubObjectsTest"));
		}
		ON_SCOPE_EXIT
		{
			if (!Redirects.IsEmpty())
			{
				FCoreRedirects::RemoveRedirectList(Redirects, TEXT("EntityMetaDataNestedSubObjectsTest"));
			}
		};
		// The metadata, read without loading the map
		TMap<FString, FString> FromMetaData;
		TMap<FString, bool> NotRepresentable;
		{
			using namespace UE::EntityMetaData;
			UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
			UTEST_NOT_NULL("Class metadata", ClassMetaData);
			ClassMetaData->Reset();
			FScanOptions Options;
			Options.ClassProvider = ClassMetaData;
			FEntityMetaDataStore Store;
			FScanResult ScanResult;
			UTEST_TRUE("The map's metadata was read", ScanPackageMetaData(MapFilename, FName(*MapPackage()), Options, Store, &ScanResult));
			Compose::ComposeDirtyEntities(ClassMetaData, Store);
			const TUniquePtr<Read::FResolvedEntityTree> Tree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Store, ClassMetaData);
			Tree->ForEachDepthFirst([&](Read::FResolvedEntityId Entity, int32 Depth)
			{
				FString Name = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree->GetName(Entity)).ToString();
				if (!Name.StartsWith(TEXT("NSO_")))
				{
					return;
				}
				// A child of a PWN instance, keyed by its instance
				const Read::FResolvedEntityId Parent = Tree->GetParent(Entity);
				if (Parent.IsSet() && UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree->GetName(Parent)).ToString().StartsWith(TEXT("NSO_WN_")))
				{
					Name = UE::EntityMetaData::Tests::GymLookup::BaseNameOf(Tree->GetName(Parent)).ToString() + TEXT("/") + Name;
				}
				const FEntityMetaDataId StoreEntityId = Tree->GetStoreEntityId(Entity);
				const UE::EntityMetaData::FMetaDataUseScope UseScope;
				const FEntityMetaDataComposedRecord* Record = Read::FindComposedRecord(*Tree, Entity);
				const FEntityMetaDataComposedComponent* Holder = Record != nullptr ? Record->Components.Find(HolderComponentName) : nullptr;
				const FString Issues = StoreEntityId.IsSet() ? LexToString(Store.GetEntityIssues(StoreEntityId)) : FString(TEXT("(no record)"));
				const FString Observed = Holder != nullptr && Holder->Class != nullptr ? DescribeRecorded(*Holder, *Holder->Class, FEntityMetaDataRecordPath(), Holder->Payload.GetScriptStruct(), Holder->Payload.GetMemory()) : FString(TEXT("no holder"));
				const FEntityMetaDataSavedRecord* OwnRecord = StoreEntityId.IsSet() ? Store.FindMetadata<FEntityMetaDataSavedRecord>(StoreEntityId) : nullptr;
				UE_LOGF(LogTemp, Display, "[NestedSubObjects] metadata %ls: %ls; issues %ls; own record %ls", *Name, *Observed, *Issues, OwnRecord != nullptr ? *FString::Printf(TEXT("with %d saved object classes"), (OwnRecord->Decoded.ExportClasses.IsSet() ? OwnRecord->Decoded.ExportClasses->ClassesByExportKey.Num() : 0)) : (StoreEntityId.IsSet() ? TEXT("none (entity without a record)") : TEXT("none (template-only)")));
				FromMetaData.Add(Name, Observed);
				NotRepresentable.Add(Name, StoreEntityId.IsSet() && EnumHasAnyFlags(Store.GetEntityIssues(StoreEntityId), EIssue::NotRepresentable));
			});
		}

		LogFieldFlags(*HolderClass);
		LogFieldFlags(*ZDetailClass);
		// Each prefab's own level, from its class metadata, against the loaded prefab. PW's holder, added there and saved whole, holds the Swap
		// object instancing gives, whose class default changed class under its name since: loading gives the new class, which the level's
		// entry, written without the reference (RecordLoadingRules::IsReferenceInstancedFromArchetype), follows
		UEntityClassMetaData* PrefabClassMetaData = UEntityClassMetaData::Get();
		for (const TCHAR* Key : { TEXT("P"), TEXT("P2"), TEXT("PC"), TEXT("PN"), TEXT("PZ"), TEXT("PS"), TEXT("PL"), TEXT("PR"), TEXT("PRD"), TEXT("PR2"), TEXT("PR2D"), TEXT("PT"), TEXT("PTD"), TEXT("PT2"), TEXT("PT2D"), TEXT("PW") })
		{
			const UEntityPrefab* Prefab = LoadPrefab(Key);
			const verse::component* LoadedHolder = HolderOf(Prefab);
			UE_LOGF(LogTemp, Display, "[NestedSubObjects] check prefab %ls: %ls", Key, *DescribeHolder(LoadedHolder));
			using namespace UE::EntityMetaData;
			const FEntityClassMetaData* Class = Prefab != nullptr && Prefab->GeneratedClass != nullptr && PrefabClassMetaData != nullptr ? PrefabClassMetaData->FindOrLoad(FTopLevelAssetPath(Prefab->GeneratedClass.Get())) : nullptr;
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			const FEntityMetaDataComposedRecord* Record = nullptr;
			if (Class != nullptr && Class->Templates.Num() > 0)
			{
				// The template root, through its node of a resolved entity tree of the template store
				const TUniquePtr<Read::FResolvedEntityTree> TemplateTree = UE::EntityMetaData::Tests::Utils::MakeBuiltTree(Class->Templates, PrefabClassMetaData);
				Record = Read::FindComposedRecord(*TemplateTree, TemplateTree->FindByStoreEntity(UE::EntityMetaData::Tests::Utils::FindFirstRoot(Class->Templates)));
			}
			const FEntityMetaDataComposedComponent* Holder = Record != nullptr ? Record->Components.Find(HolderComponentName) : nullptr;
			const FString Observed = Holder != nullptr && Holder->Class != nullptr ? DescribeRecorded(*Holder, *Holder->Class, FEntityMetaDataRecordPath(), Holder->Payload.GetScriptStruct(), Holder->Payload.GetMemory()) : FString(TEXT("no holder"));
			TestNotNull(*FString::Printf(TEXT("Prefab %s: loads with its holder"), Key), LoadedHolder);
			const FString FromLoading = LoadedHolder != nullptr ? DescribeObject(*LoadedHolder) : FString(TEXT("no holder"));
			UE_LOGF(LogTemp, Display, "[NestedSubObjects] check prefab %ls metadata: %ls; %ls", Key, *Observed, Observed == FromLoading ? TEXT("AGREE") : TEXT("DIFFER"));
			TestEqual(*FString::Printf(TEXT("Prefab %s (its own level): metadata agrees with loading"), Key), Observed, FromLoading);
		}
		if (const verse::entity* PWNRoot = PrefabRootOf(LoadPrefab(TEXT("PWN"))))
		{
			for (const TCHAR* ChildName : NestedSwapChildren)
			{
				const verse::entity* Child = FindChildNamed(*PWNRoot, ChildName);
				UE_LOGF(LogTemp, Display, "[NestedSubObjects] check prefab PWN/%ls: %ls", ChildName, *DescribeHolder(Child != nullptr ? FindComponentNamed(*Child, HolderComponentName) : nullptr));
			}
		}
		UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename);
		UTEST_NOT_NULL("The map loads", World);
		const TMap<FString, FString> Expected = ExpectedLoading(RenameMode);
		for (const TPair<const TCHAR*, const TCHAR*>& Spec : InstanceSpecs())
		{
			const verse::entity* Instance = FindLevelChild(*World, Spec.Key);
			const verse::component* Holder = Instance != nullptr ? FindComponentNamed(*Instance, HolderComponentName) : nullptr;
			UE_LOGF(LogTemp, Display, "[NestedSubObjects] check %ls: %ls", Spec.Key, *DescribeHolder(Holder));
			if (!TestNotNull(*FString::Printf(TEXT("%s: loads with its holder"), Spec.Key), Holder))
			{
				continue;
			}
			LogLoadOrder(Spec.Key, *Holder);
			if (FCString::Strcmp(Spec.Key, TEXT("NSO_I_New")) == 0 || FCString::Strcmp(Spec.Key, TEXT("NSO_Z_New")) == 0)
			{
				// The two export orders KEB_SameNameSubObjectsShareOneObject is measured in: the instance's own object exported before its holder,
				// and after it
				const UObject* Own = GetObjectField(*Holder, "Detail");
				const bool bOwnFirst = FCString::Strcmp(Spec.Key, TEXT("NSO_I_New")) == 0;
				TestTrue(*FString::Printf(TEXT("%s: its own object is exported %s its holder"), Spec.Key, bOwnFirst ? TEXT("before") : TEXT("after")), Own != nullptr && Own->GetLinker() != nullptr && Holder->GetLinker() != nullptr && (Own->GetLinkerIndex() < Holder->GetLinkerIndex()) == bOwnFirst);
			}
			const FString FromLoading = DescribeObject(*Holder);
			if (TestNotNull(*FString::Printf(TEXT("%s: loading is pinned"), Spec.Key), Expected.Find(Spec.Key)))
			{
				TestEqual(*FString::Printf(TEXT("%s: Loading (pinned)"), Spec.Key), FromLoading, Expected[Spec.Key]);
			}
			const FString* Observed = FromMetaData.Find(Spec.Key);
			if (TestNotNull(*FString::Printf(TEXT("%s: metadata lists the instance"), Spec.Key), Observed))
			{
				TestEqual(*FString::Printf(TEXT("%s: metadata agrees with loading"), Spec.Key), *Observed, FromLoading);
			}
		}
		// The plain entities' holders, saved whole at the map's level
		for (const TCHAR* Name : PlainHolderEntities)
		{
			const verse::entity* Plain = FindLevelChild(*World, Name);
			const verse::component* Holder = Plain != nullptr ? FindComponentNamed(*Plain, HolderComponentName) : nullptr;
			UE_LOGF(LogTemp, Display, "[NestedSubObjects] check %ls: %ls", Name, *DescribeHolder(Holder));
			if (!TestNotNull(*FString::Printf(TEXT("%s: loads with its holder"), Name), Holder))
			{
				continue;
			}
			const FString FromLoading = DescribeObject(*Holder);
			const FString* Observed = FromMetaData.Find(Name);
			if (TestNotNull(*FString::Printf(TEXT("%s: metadata lists it"), Name), Observed))
			{
				TestEqual(*FString::Printf(TEXT("%s: metadata agrees with loading"), Name), *Observed, FromLoading);
			}
		}
		// The KEB_InstanceSubObjectKeepsSavedClass scenario inside a prefab's package: PWN's children, through each instance of PWN
		for (const TCHAR* InstanceName : NestedSwapInstances)
		{
			const verse::entity* Instance = FindLevelChild(*World, InstanceName);
			if (!TestNotNull(*FString::Printf(TEXT("%s: loads"), InstanceName), Instance))
			{
				continue;
			}
			for (const TCHAR* ChildName : NestedSwapChildren)
			{
				const FString Key = FString::Printf(TEXT("%s/%s"), InstanceName, ChildName);
				const verse::entity* Child = FindChildNamed(*Instance, ChildName);
				const verse::component* Holder = Child != nullptr ? FindComponentNamed(*Child, HolderComponentName) : nullptr;
				UE_LOGF(LogTemp, Display, "[NestedSubObjects] check %ls: %ls", *Key, *DescribeHolder(Holder));
				if (!TestNotNull(*FString::Printf(TEXT("%s: loads with its holder"), *Key), Holder))
				{
					continue;
				}
				const FString FromLoading = DescribeObject(*Holder);
				if (TestNotNull(*FString::Printf(TEXT("%s: loading is pinned"), *Key), Expected.Find(Key)))
				{
					TestEqual(*FString::Printf(TEXT("%s: Loading (pinned)"), *Key), FromLoading, Expected[Key]);
				}
				const FString* Observed = FromMetaData.Find(Key);
				if (!TestNotNull(*FString::Printf(TEXT("%s: metadata lists the child"), *Key), Observed))
				{
					continue;
				}
				// A child with a record of its own at the instance level keeps its saved classes through it (the instance-level rule); one the
				// instance's package exports without a record reads its record from PWN, so the metadata cannot say the class loading keeps:
				// it is flagged NotRepresentable instead
				const bool bOwnRecordAtInstance = Key == TEXT("NSO_WN_Inst/NSO_WN_Ctrl");
				if (bOwnRecordAtInstance)
				{
					TestEqual(*FString::Printf(TEXT("%s: metadata agrees with loading"), *Key), *Observed, FromLoading);
					TestFalse(*FString::Printf(TEXT("%s: not flagged"), *Key), NotRepresentable.FindRef(Key));
				}
				else
				{
					TestTrue(*FString::Printf(TEXT("%s: flagged NotRepresentable (its record is PWN's, loading keeps the class its own package saved)"), *Key), NotRepresentable.FindRef(Key));
				}
			}
		}
		return true;
	};

	// Each step starts as a new editor process would (ResetSessionForNextStep), with a Verse build in the session where a new process
	// would compile the rename types written by the step before
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { ProbeFolder() },
		.ClassNameTokens = { TEXT("NSO_Prefab_") },
		.RescanPaths = { ProbeFolder() },
	};
	ON_SCOPE_EXIT
	{
		// The rename types are not kept: their file deleted, and their classes dropped by a Verse build
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(RenameVerseFile()), /*RequireExists*/ false, /*Tree*/ true);
		UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, RenameVerseFile());
	};
	// A file an earlier run left (an editor that crashed or was ended) is deleted before the write
	IFileManager::Get().DeleteDirectory(*FPaths::GetPath(RenameVerseFile()), /*RequireExists*/ false, /*Tree*/ true);
	bool bPassed = RunStep(TEXT("Write"), FString());
	bPassed = bPassed && UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, RenameVerseFile());
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, TEXT("NestedSubObjects after Write and its Verse build"));
	for (const TCHAR* Step : { TEXT("Author"), TEXT("Mutate"), TEXT("Rename") })
	{
		bPassed = bPassed && RunStep(Step, FString());
		if (bPassed && FCString::Strcmp(Step, TEXT("Rename")) == 0)
		{
			bPassed = UE::EntityMetaData::Tests::Utils::BuildVerseAsNewSession(*this, RenameVerseFile());
		}
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("NestedSubObjects after %s"), Step));
	}
	for (const TCHAR* RenameMode : { TEXT("none"), TEXT("redirect") })
	{
		bPassed = bPassed && RunStep(TEXT("Check"), RenameMode);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("NestedSubObjects after Check %s"), RenameMode));
	}
	// The re-save canary of KEB_InstanceSubObjectKeepsSavedClass: the map saved again, then saved again after PW is compiled with it open
	for (const TCHAR* ResaveMode : { TEXT("plain"), TEXT("compile") })
	{
		bPassed = bPassed && RunStep(TEXT("Resave"), ResaveMode);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("NestedSubObjects after Resave %s"), ResaveMode));
		bPassed = bPassed && RunStep(TEXT("ResaveCheck"), ResaveMode);
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("NestedSubObjects after ResaveCheck %s"), ResaveMode));
	}
	return bPassed;
}

/**
 * An object saved whole saves every property but the reference of a single subobject field that holds the object instancing gave it (an
 * instance of the class default's object at that field): for that field, only the object's values are saved
 * (RecordLoadingRules::IsReferenceInstancedFromArchetype).
 *
 * Content: two plain entities of a map, each with a holder component H (an entity_metadata_nested_holder_component, whose subobject field Detail
 * holds an entity_metadata_nested_detail with its own subobject field Noise) created at the map's level:
 * - NSO_I_Edit's holder keeps the Detail instancing gave it and sets that Detail's Scale to 7 (the overrides say what is saved);
 * - NSO_I_New's holder puts a new entity_metadata_nested_detail in Detail (Scale 5): the new object is saved whole, and the new object's own Noise is
 *   the object instancing gave it.
 *
 * Format, in the records the map's save wrote:
 * - NSO_I_Edit's header entry of Detail holds values only (bValuesOnly);
 * - NSO_I_New's header entry of Detail sets the reference (not bValuesOnly), and NSO_I_New's entry of Detail.Noise holds values only
 *   (bValuesOnly, by the IsReferenceInstancedFromArchetype rule).
 * The written operations are logged.
 *
 * Parity: 3 passes, each changing a class default as a changed Verse class would, then loading the map again after a session reset as a
 * new editor process would start (the holder class stays in memory with its changed default object):
 * - pass 1: the holder class's default object holds at Detail an object of another name;
 * - pass 2: the holder class's default object holds at Detail an entity_metadata_nested_detail_alt under the original object name;
 * - pass 3: entity_metadata_nested_detail's default object holds at Noise an object of another name.
 * Loading gives NSO_I_Edit's Detail what instancing gives it then (with another name: a new object with its archetype's values, Scale 1;
 * the saved values reach nothing), and NSO_I_New keeps its own object; the metadata reads the same for both. The class default objects
 * are put back at the end.
 * The test types are those of Parity.NestedSubObjects (entity_metadata_nested_types.verse, VerseContent plugin): nothing to check where that plugin
 * is not enabled, a failure where it is and the types are not found.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataInstancedReferenceFromArchetypeTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.InstancedReferenceFromArchetype", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataInstancedReferenceFromArchetypeTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::NestedSubObjects;
	using namespace UE::EntityMetaData;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, UE::EntityMetaData::Tests::Utils::TestContentPlugin, TEXT("the nested subobject test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	// Removed when the test returns, after the content folder is deleted
	TArray<UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules> TestRules;
	RegisterRules(TestRules);
	UClass* HolderClass = FindLiveClass(HolderClassName);
	UClass* DetailClass = FindLiveClass(DetailClassName);
	UClass* DetailAltClass = FindLiveClass(DetailAltClassName);
	UTEST_NOT_NULL("The test types (entity_metadata_nested_types.verse): holder", HolderClass);
	UTEST_NOT_NULL("The test types (entity_metadata_nested_types.verse): detail", DetailClass);
	UTEST_NOT_NULL("The test types (entity_metadata_nested_types.verse): detail alt", DetailAltClass);
	const FObjectProperty* DetailField = CastField<FObjectProperty>(FindByVerseName(HolderClass, "Detail"));
	UObject* HolderDefaults = HolderClass->GetDefaultObject();
	UObject* const OriginalTemplate = DetailField != nullptr ? DetailField->GetObjectPropertyValue_InContainer(HolderDefaults) : nullptr;
	UTEST_NOT_NULL("The holder class's default object holds a Detail", OriginalTemplate);
	const FName OriginalTemplateName = OriginalTemplate->GetFName();
	// Kept alive while the class default object holds another object at Detail (the session resets collect garbage)
	const TStrongObjectPtr<UObject> KeepOriginalTemplate(OriginalTemplate);

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("InstancedReferenceFromArchetype"));
	const FString MapPath = TestContent.GetPackagePath() / TEXT("NSO_I_Map");
	const FString MapFilename = FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension());
	const TCHAR* const EditName = TEXT("NSO_I_Edit");
	const TCHAR* const NewName = TEXT("NSO_I_New");

	// entity_metadata_nested_detail's default object's Noise, which instancing gives a new entity_metadata_nested_detail (NSO_I_New's)
	UObject* DetailDefaults = DetailClass->GetDefaultObject();
	const FObjectProperty* NoiseField = CastField<FObjectProperty>(FindByVerseName(DetailClass, "Noise"));
	UObject* const OriginalNoise = NoiseField != nullptr ? NoiseField->GetObjectPropertyValue_InContainer(DetailDefaults) : nullptr;
	UTEST_NOT_NULL("entity_metadata_nested_detail's default object holds a Noise", OriginalNoise);
	const TStrongObjectPtr<UObject> KeepOriginalNoise(OriginalNoise);

	// The class default objects are put back however the test ends, and what the metadata built from them is dropped
	UObject* ChangedTemplate = nullptr;
	UObject* ChangedNoise = nullptr;
	auto RestoreDefaults = [&]()
	{
		if (ChangedNoise != nullptr)
		{
			NoiseField->SetObjectPropertyValue_InContainer(DetailDefaults, OriginalNoise);
			ChangedNoise->MarkAsGarbage();
			ChangedNoise = nullptr;
		}
		if (ChangedTemplate != nullptr)
		{
			DetailField->SetObjectPropertyValue_InContainer(HolderDefaults, OriginalTemplate);
			if (ChangedTemplate->GetFName() == OriginalTemplateName)
			{
				ChangedTemplate->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
			}
			ChangedTemplate->MarkAsGarbage();
			ChangedTemplate = nullptr;
		}
		if (OriginalTemplate->GetFName() != OriginalTemplateName)
		{
			OriginalTemplate->Rename(*OriginalTemplateName.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
		}
		Generated::InvalidateGeneratedStructs();
	};
	ON_SCOPE_EXIT
	{
		RestoreDefaults();
	};

	// Author: the two holders, saved
	{
		UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
		UTEST_TRUE("Map saved (first)", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();
		verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
		// Created as the editor creates entities (their packages dirtied, so that the map's save writes them)
		verse::entity* Edit = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(EditName));
		verse::component* EditHolder = Edit != nullptr ? AddComponentNamed(HolderClass, HolderComponentName, *Edit) : nullptr;
		UTEST_NOT_NULL("NSO_I_Edit has its holder", EditHolder);
		UObject* Instanced = GetObjectField(*EditHolder, "Detail");
		UTEST_NOT_NULL("NSO_I_Edit's Detail", Instanced);
		UTEST_TRUE("NSO_I_Edit's Detail is the object instancing gave it", Instanced->GetArchetype() == OriginalTemplate);
		SetDouble("Scale", 7.0, *Instanced);
		verse::entity* New = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, verse::entity::StaticClass()).SetEntityName(NewName));
		verse::component* NewHolder = New != nullptr ? AddComponentNamed(HolderClass, HolderComponentName, *New) : nullptr;
		UTEST_NOT_NULL("NSO_I_New has its holder", NewHolder);
		UObject* Replacement = ReplaceObjectField("Detail", DetailClass, *NewHolder);
		UTEST_NOT_NULL("NSO_I_New's new Detail", Replacement);
		SetDouble("Scale", 5.0, *Replacement);
		UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
		World = GEditor->GetEditorWorldContext().World();

		// Format: what the save wrote for Detail
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
		UTEST_NOT_NULL("World metadata of the saved map", WorldMetaData);
		const verse::entity* SavedEdit = FindLevelChild(*World, EditName);
		const verse::entity* SavedNew = FindLevelChild(*World, NewName);
		UTEST_NOT_NULL("NSO_I_Edit is in the saved map", SavedEdit);
		UTEST_NOT_NULL("NSO_I_New is in the saved map", SavedNew);
		const FFieldEntry EditEntry = FindSavedFieldEntry(WorldMetaData->GetStore(), *SavedEdit, HolderComponentName, "Detail");
		const FFieldEntry NewEntry = FindSavedFieldEntry(WorldMetaData->GetStore(), *SavedNew, HolderComponentName, "Detail");
		AddInfo(FString::Printf(TEXT("Saved header entries of Detail: NSO_I_Edit %s (values only %d, object %s; %s), NSO_I_New %s (values only %d, object %s; %s)."), LexOperation(EditEntry.Operation), EditEntry.bValuesOnly ? 1 : 0, *EditEntry.ObjectPath, *EditEntry.Diagnostics, LexOperation(NewEntry.Operation), NewEntry.bValuesOnly ? 1 : 0, *NewEntry.ObjectPath, *NewEntry.Diagnostics));
		UTEST_TRUE("NSO_I_Edit: its record has a header entry of Detail", EditEntry.bFound);
		TestTrue(TEXT("NSO_I_Edit: the entry holds values only (bValuesOnly)"), EditEntry.bValuesOnly);
		UTEST_TRUE("NSO_I_New: its record has a header entry of Detail", NewEntry.bFound);
		TestFalse(TEXT("NSO_I_New: the entry sets the reference (not bValuesOnly)"), NewEntry.bValuesOnly);
		// The new Detail is saved whole; its own Noise is the object instancing gave it: values only
		const FFieldEntry NoiseEntry = FindSavedFieldEntry(WorldMetaData->GetStore(), *SavedNew, HolderComponentName, "Detail.Noise");
		AddInfo(FString::Printf(TEXT("Saved header entry of Detail.Noise: NSO_I_New %s (values only %d, object %s; %s)."), LexOperation(NoiseEntry.Operation), NoiseEntry.bValuesOnly ? 1 : 0, *NoiseEntry.ObjectPath, *NoiseEntry.Diagnostics));
		UTEST_TRUE("NSO_I_New: its record has a header entry of Detail.Noise", NoiseEntry.bFound);
		TestTrue(TEXT("NSO_I_New: the entry of the new Detail's Noise, which instancing gave it, holds values only (bValuesOnly)"), NoiseEntry.bValuesOnly);
	}

	// Parity, after each change of the class default's object at Detail
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { TestContent.GetPackagePath() },
	};
	for (const TCHAR* Change : { TEXT("another name"), TEXT("another class under the same name"), TEXT("a Noise of another name in entity_metadata_nested_detail's default") })
	{
		RestoreDefaults();
		const EObjectFlags TemplateFlags = OriginalTemplate->GetMaskedFlags(RF_Public | RF_ArchetypeObject | RF_DefaultSubObject | RF_Transactional);
		if (FCString::Strcmp(Change, TEXT("another name")) == 0)
		{
			ChangedTemplate = NewObject<UObject>(HolderDefaults, DetailClass, MakeUniqueObjectName(HolderDefaults, DetailClass, TEXT("ChangedDetail")), TemplateFlags);
			DetailField->SetObjectPropertyValue_InContainer(HolderDefaults, ChangedTemplate);
		}
		else if (FCString::Strcmp(Change, TEXT("another class under the same name")) == 0)
		{
			OriginalTemplate->Rename(*MakeUniqueObjectName(HolderDefaults, DetailClass, TEXT("OriginalDetail")).ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
			ChangedTemplate = NewObject<UObject>(HolderDefaults, DetailAltClass, OriginalTemplateName, TemplateFlags);
			DetailField->SetObjectPropertyValue_InContainer(HolderDefaults, ChangedTemplate);
		}
		else
		{
			UClass* NoiseClass = OriginalNoise->GetClass();
			ChangedNoise = NewObject<UObject>(DetailDefaults, NoiseClass, MakeUniqueObjectName(DetailDefaults, NoiseClass, TEXT("ChangedNoise")), OriginalNoise->GetMaskedFlags(RF_Public | RF_ArchetypeObject | RF_DefaultSubObject | RF_Transactional));
			NoiseField->SetObjectPropertyValue_InContainer(DetailDefaults, ChangedNoise);
		}
		Generated::InvalidateGeneratedStructs();
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("InstancedReferenceFromArchetype before the load with %s"), Change));

		UWorld* World = UEditorLoadingAndSavingUtils::LoadMap(MapFilename);
		UTEST_NOT_NULL("Map loaded again", World);
		UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
		UEntityClassMetaData* ClassMetaData = UEntityClassMetaData::Get();
		UTEST_NOT_NULL("World metadata", WorldMetaData);
		UTEST_NOT_NULL("Class metadata", ClassMetaData);
		const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
		Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
		UTEST_NOT_NULL("The world's resolved entity tree", Tree);
		for (const TCHAR* Name : { EditName, NewName })
		{
			const verse::entity* Loaded = FindLevelChild(*World, Name);
			const verse::component* Holder = Loaded != nullptr ? FindComponentNamed(*Loaded, HolderComponentName) : nullptr;
			if (!TestNotNull(*FString::Printf(TEXT("%s (%s): loads with its holder"), Name, Change), Holder))
			{
				continue;
			}
			const FString FromLoading = DescribeObject(*Holder);
			const UE::EntityMetaData::FEntityMetaDataId Id = Store.FindEntity(FSoftObjectPath(Loaded));
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			const FEntityMetaDataComposedRecord* Record = Id.IsSet() ? Read::FindComposedRecord(*Tree, Tree->FindByStoreEntity(Id)) : nullptr;
			const FEntityMetaDataComposedComponent* Composed = Record != nullptr ? Record->Components.Find(HolderComponentName) : nullptr;
			const FString FromMetaData = Composed != nullptr && Composed->Class != nullptr ? DescribeRecorded(*Composed, *Composed->Class, FEntityMetaDataRecordPath(), Composed->Payload.GetScriptStruct(), Composed->Payload.GetMemory()) : FString(TEXT("no holder"));
			UE_LOGF(LogTemp, Display, "[InstancedReferenceFromArchetype] %ls with %ls: loading %ls; metadata %ls", Name, Change, *FromLoading, *FromMetaData);
			TestEqual(*FString::Printf(TEXT("%s (%s): metadata agrees with loading"), Name, Change), FromMetaData, FromLoading);
		}
		// Loading pinned: with another name, NSO_I_Edit's Detail is the new object instancing gives, its archetype's values (Scale 1)
		if (FCString::Strcmp(Change, TEXT("another name")) == 0)
		{
			const verse::entity* Edit = FindLevelChild(*World, EditName);
			const verse::component* Holder = Edit != nullptr ? FindComponentNamed(*Edit, HolderComponentName) : nullptr;
			const UObject* Detail = Holder != nullptr ? GetObjectField(*Holder, "Detail") : nullptr;
			TestTrue(TEXT("Loading: NSO_I_Edit's Detail is instanced from the changed class default"), Detail != nullptr && Detail->GetArchetype() == ChangedTemplate);
			TestEqual(TEXT("Loading: NSO_I_Edit's saved Scale reaches nothing"), Detail != nullptr ? GetDoubleValue(*Detail, "Scale") : -1.0, 1.0);
		}
		UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, *FString::Printf(TEXT("InstancedReferenceFromArchetype after the load with %s"), Change));
	}
	return true;
}

/**
 * Subobjects that loading pairs with their archetypes by name, metadata against loading, in two sub-checks on one map, saved once, the
 * session reset once before the map is loaded. H is the holder component of each sub-check's prefabs.
 *
 * Parity.NestedSubObjectsNameChain: subobjects whose outer is not the object that holds them (flat outers).
 * - Loading pairs a subobject with its archetype by its real outer chain plus its name, and instances every array element under the
 *   component; the metadata must do the same (the subobject name chain key, from SubObjectNameChain), not follow the subobjects that hold
 *   each field along the subobject property path, which are not the outers here.
 * - Verse makes flat objects for a class default that nests one object initializer inside another (Detail := D{ Noise := N{} } gives both
 *   objects the class default object as outer), and instancing keeps that shape in every prefab and instance.
 * Steps (H is an entity_metadata_nested_holder_component, Detail its entity_metadata_nested_detail, Noise the Detail's
 * entity_metadata_nested_noise):
 * - NC_PF, a prefab, adds H and puts in H's Detail.Noise a new entity_metadata_nested_noise whose outer is H, not Detail (Frequency 3);
 * - NC_PR, a prefab, does the same (Frequency 3);
 * - NC_PE, a prefab, adds H, replaces H's Detail by a new entity_metadata_nested_list_detail, and puts at its Noises[0] a new
 *   entity_metadata_nested_noise whose outer is H (Frequency 5);
 * - H's class default object gets at Detail.Noise an entity_metadata_nested_noise_sub whose outer is the class default object (Frequency 4,
 *   Grain 2), in memory only, put back when the test returns; then NC_PD, a prefab, adds H, and sets only Grain 7 on the Noise instancing
 *   gave its Detail;
 * - the map, saved: NC_Flat_Ctrl and NC_Flat_Edit (Detail.Noise.Frequency 6) are instances of NC_PF; NC_Replace_Ctrl and NC_Replace_Edit
 *   (Detail.Noise.Frequency 6) of NC_PR; NC_Elem_Ctrl of NC_PE; NC_Deep_Ctrl of NC_PD;
 * - then NC_PR renames its flat Noise away, puts in Detail.Noise a new entity_metadata_nested_noise of the old name created inside Detail
 *   (Frequency 8), and is saved again;
 * - the session is reset, the map is loaded, and each instance's holder read from the metadata is compared with the loaded holder.
 * Results:
 * - the four shapes: flat steady state (NC_Flat_*), same-name replacement (NC_Replace_Edit), two levels down under an object new at its level
 *   (NC_Deep_Ctrl), a flat element of a nested array (NC_Elem_Ctrl);
 * - every case agrees with loading, or reads NotRepresentable;
 * - the outers of the flat objects are checked in the prefabs, and logged for the instances.
 * Example: NC_Replace_Edit sets Frequency 6 on the flat Noise it inherits from its prefab NC_PR; then NC_PR replaces that Noise by a new
 * object of the same name created inside Detail, with Frequency 8. Loading gives 8: the instance's saved values reach the old flat object,
 * which nothing references any more. The metadata gives 8 too: the saved values were for the Noise directly under H, the field now holds
 * the one inside Detail, another object of the same name (RecordLoadingRules::KeepsValuesSavedFor).
 *
 * Parity.NestedSubObjectsTwoFields: two single subobject fields that end up holding objects of one name: loading gives both fields one
 * object (KEB_SameNameSubObjectsShareOneObject, measured here for two single fields; Parity.NestedSubObjects measures a single field and an
 * array element).
 * Steps (H is an entity_metadata_nested_two_slot_holder_component, whose single fields FirstSlot and SecondSlot each hold an
 * entity_metadata_nested_detail by default, as a mesh component's two material slots):
 * - NT_P, a prefab, adds H and is saved;
 * - the map places NT_I, an instance of NT_P, puts in NT_I's FirstSlot a new entity_metadata_nested_detail created as the details panel creates
 *   one (Scale 7), and is saved: the new object's name is the class name with the first free number under NT_I's H ("<class>_0");
 * - NT_P puts in its SecondSlot a new entity_metadata_nested_detail, created the same way (Scale 3), and only NT_P is saved: under NT_P's H, the
 *   first free number gives the new object the name of NT_I's FirstSlot object (same name, another outer). When the names differ the scenario
 *   is not reached: the sub-check fails with "Scenario not reached".
 * - the session is reset and the map loaded.
 * Checked on the loaded NT_I:
 * - loading: FirstSlot and SecondSlot hold one object, with NT_I's values (Scale 7), whose archetype is NT_P's SecondSlot object;
 * - the metadata: the composed record's values at FirstSlot and SecondSlot both give Scale 7; the whole holder read from the metadata
 *   agrees with loading, or the entity reads NotRepresentable.
 *
 * The two sub-checks share nothing but the map, the record rules (RegisterRules) and the session reset: their holders are of different
 * classes, and the first free number of a new subobject's name is counted under its own outer. NT_P is made before NameChain changes H's
 * class default object, which TwoFields' holder class does not inherit from. Every event a sub-check adds has the sub-check's name for its
 * context; a sub-check that stops at a failed condition runs none of its later steps, and the other one goes on. The steps both share (the
 * map, its save, the reset, the load and the world's metadata) end the test when they fail.
 *
 * The test types are those of Parity.NestedSubObjects (entity_metadata_nested_types.verse, VerseContent plugin): nothing to check where that
 * plugin is not enabled, a failure where it is and the types are not found. Content lives in a folder of its own per run
 * (FScopedTestContentFolder), deleted at the end.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FEntityMetaDataNestedSubObjectsPairedByNameTest, UE_ENTITY_METADATA_MANUAL_TESTS ".Parity.NestedSubObjectsPairedByName", UE_ENTITY_METADATA_MANUAL_TEST_FLAGS)
bool FEntityMetaDataNestedSubObjectsPairedByNameTest::RunTest(const FString& Parameters)
{
	if (!UE::EntityMetaData::Tests::Hooks::CanReplaceEditorMap(*this))
	{
		return false;
	}
	using namespace UE::EntityMetaData::Tests::NestedSubObjects;
	using namespace UE::EntityMetaData;

	if (!UE::EntityMetaData::Tests::Utils::IsTestPluginEnabled(*this, UE::EntityMetaData::Tests::Utils::TestContentPlugin, TEXT("the nested subobject test types (entity_metadata_nested_types.verse)")))
	{
		return true;
	}
	UE_ENTITY_METADATA_SAVING_TEST_SETTINGS();
	UE_ENTITY_METADATA_WORLD_READING_TEST_SETTINGS();
	// Removed when the test returns, after the content folder is deleted
	TArray<UE::EntityMetaData::Tests::Hooks::FScopedComponentRecordRules> TestRules;
	RegisterRules(TestRules);

	const TCHAR* const NameChain = TEXT("Parity.NestedSubObjectsNameChain");
	const TCHAR* const TwoFields = TEXT("Parity.NestedSubObjectsTwoFields");
	bool bNameChainRuns = true;
	bool bTwoFieldsRuns = true;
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

	UClass* HolderClass = nullptr;
	UClass* NoiseClass = nullptr;
	UClass* NoiseSubClass = nullptr;
	UClass* ListDetailClass = nullptr;
	// The holder class default's Detail.Noise, replaced in memory for NC_PD and put back when the test returns, after the content folder is deleted
	UObject* HolderDefaults = nullptr;
	UObject* DetailOfDefaults = nullptr;
	const FObjectProperty* NoiseField = nullptr;
	UObject* OriginalNoise = nullptr;
	TStrongObjectPtr<UObject> KeepOriginalNoise;
	UObject* FlatDefaultNoise = nullptr;
	ON_SCOPE_EXIT
	{
		if (FlatDefaultNoise != nullptr)
		{
			NoiseField->SetObjectPropertyValue_InContainer(DetailOfDefaults, OriginalNoise);
			FlatDefaultNoise->MarkAsGarbage();
			Generated::InvalidateGeneratedStructs();
		}
	};
	RunStep(NameChain, bNameChainRuns, [&]() -> bool
	{
		HolderClass = FindLiveClass(HolderClassName);
		NoiseClass = FindLiveClass(TEXT("entity_metadata_nested_noise"));
		NoiseSubClass = FindLiveClass(NoiseSubClassName);
		ListDetailClass = FindLiveClass(TEXT("entity_metadata_nested_list_detail"));
		UTEST_NOT_NULL("The test types (entity_metadata_nested_types.verse): holder", HolderClass);
		UTEST_NOT_NULL("The test types (entity_metadata_nested_types.verse): noise", NoiseClass);
		UTEST_NOT_NULL("The test types (entity_metadata_nested_types.verse): noise sub", NoiseSubClass);
		UTEST_NOT_NULL("The test types (entity_metadata_nested_types.verse): list detail", ListDetailClass);
		HolderDefaults = HolderClass->GetDefaultObject();
		DetailOfDefaults = GetObjectField(*HolderDefaults, "Detail");
		UTEST_NOT_NULL("The holder class's default object holds a Detail", DetailOfDefaults);
		NoiseField = CastField<FObjectProperty>(FindByVerseName(DetailOfDefaults->GetClass(), "Noise"));
		OriginalNoise = NoiseField != nullptr ? NoiseField->GetObjectPropertyValue_InContainer(DetailOfDefaults) : nullptr;
		UTEST_NOT_NULL("The holder class default's Detail holds a Noise", OriginalNoise);
		AddInfo(FString::Printf(TEXT("The holder class default's Detail.Noise %s has the outer %s."), *OriginalNoise->GetName(), *GetNameSafe(OriginalNoise->GetOuter())));
		KeepOriginalNoise.Reset(OriginalNoise);
		return true;
	});

	UClass* TwoSlotHolderClass = nullptr;
	UClass* DetailClass = nullptr;
	const FObjectProperty* FirstSlotField = nullptr;
	const FObjectProperty* SecondSlotField = nullptr;
	const FProperty* ScaleField = nullptr;
	RunStep(TwoFields, bTwoFieldsRuns, [&]() -> bool
	{
		TwoSlotHolderClass = FindLiveClass(TwoSlotHolderClassName);
		DetailClass = FindLiveClass(DetailClassName);
		UTEST_NOT_NULL("The test type entity_metadata_nested_two_slot_holder_component (entity_metadata_nested_types.verse)", TwoSlotHolderClass);
		UTEST_NOT_NULL("The test type entity_metadata_nested_detail (entity_metadata_nested_types.verse)", DetailClass);
		FirstSlotField = CastField<FObjectProperty>(FindByVerseName(TwoSlotHolderClass, "FirstSlot"));
		SecondSlotField = CastField<FObjectProperty>(FindByVerseName(TwoSlotHolderClass, "SecondSlot"));
		ScaleField = FindByVerseName(DetailClass, "Scale");
		UTEST_NOT_NULL("The holder's field FirstSlot", FirstSlotField);
		UTEST_NOT_NULL("The holder's field SecondSlot", SecondSlotField);
		UTEST_NOT_NULL("The detail's field Scale", ScaleField);
		{
			const UObject* TwoSlotHolderDefaults = TwoSlotHolderClass->GetDefaultObject();
			const UObject* DefaultFirstSlot = FirstSlotField->GetObjectPropertyValue_InContainer(TwoSlotHolderDefaults);
			const UObject* DefaultSecondSlot = SecondSlotField->GetObjectPropertyValue_InContainer(TwoSlotHolderDefaults);
			AddInfo(FString::Printf(TEXT("The holder class default's FirstSlot is %s, its SecondSlot %s."), *GetPathNameSafe(DefaultFirstSlot), *GetPathNameSafe(DefaultSecondSlot)));
			UTEST_TRUE("The holder class default holds two objects, one in FirstSlot and another in SecondSlot", DefaultFirstSlot != nullptr && DefaultSecondSlot != nullptr && DefaultFirstSlot != DefaultSecondSlot);
		}
		return true;
	});

	const UE::EntityMetaData::Tests::FScopedTestContentFolder TestContent(*this, TEXT("NestedSubObjectsPairedByName"));
	const FString Folder = TestContent.GetPackagePath();
	const FString RunId = TestContent.GetRunId();

	// NT_P: a prefab whose root is a plain entity, with H added; made before NameChain changes its holder's class default object
	const FString TwoFieldsPrefabName = FString::Printf(TEXT("NT_P_%s"), *RunId);
	const FString TwoFieldsPrefabPath = Folder / TwoFieldsPrefabName;
	const TCHAR* const TwoFieldsInstanceName = TEXT("NT_I");
	UEntityPrefab* TwoFieldsPrefab = nullptr;
	RunStep(TwoFields, bTwoFieldsRuns, [&]() -> bool
	{
		TwoFieldsPrefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *TwoFieldsPrefabName, TwoFieldsPrefabPath);
		verse::entity* PrefabRoot = PrefabRootOf(TwoFieldsPrefab);
		UTEST_TRUE("NT_P with its holder", PrefabRoot != nullptr && AddComponentNamed(TwoSlotHolderClass, HolderComponentName, *PrefabRoot) != nullptr);
		UTEST_TRUE("NT_P saved", SavePrefab(*TwoFieldsPrefab));
		return true;
	});

	UEntityPrefab* FlatPrefab = nullptr;
	UEntityPrefab* ReplacePrefab = nullptr;
	UEntityPrefab* ElementPrefab = nullptr;
	UEntityPrefab* DeepPrefab = nullptr;
	RunStep(NameChain, bNameChainRuns, [&]() -> bool
	{
		// A prefab whose root is a plain entity, with H added
		const auto MakePrefab = [&](const TCHAR* InKey) -> UEntityPrefab*
		{
			const FString Name = FString::Printf(TEXT("NC_%s_%s"), InKey, *RunId);
			UEntityPrefab* Prefab = UE::SceneGraphUtil::CreatePrefabOfType(TSubclassOf<verse::entity>(verse::entity::StaticClass()), *Name, Folder / Name);
			verse::entity* Root = PrefabRootOf(Prefab);
			return Root != nullptr && AddComponentNamed(HolderClass, HolderComponentName, *Root) != nullptr ? Prefab : nullptr;
		};
		// A new entity_metadata_nested_noise put in the holder's Detail.Noise with the holder as its outer, not Detail: the shape Verse gives a
		// nested initializer
		const auto PutFlatNoise = [&](verse::component& InOutHolder, double InFrequency) -> UObject*
		{
			UObject* Detail = GetObjectField(InOutHolder, "Detail");
			UObject* Flat = Detail != nullptr ? NewSubObject(InOutHolder, NoiseClass) : nullptr;
			if (Detail != nullptr && Flat != nullptr)
			{
				SetObjectField("Noise", Flat, *Detail);
				SetDouble("Frequency", InFrequency, *Flat);
			}
			return Flat;
		};

		// NC_PF and NC_PR: a flat Detail.Noise
		FlatPrefab = MakePrefab(TEXT("PF"));
		UTEST_NOT_NULL("NC_PF with its holder", FlatPrefab);
		const UObject* FlatNoise = PutFlatNoise(*HolderOf(FlatPrefab), 3.0);
		UTEST_TRUE("Scenario: NC_PF's Detail.Noise has the holder as its outer", FlatNoise != nullptr && FlatNoise->GetOuter() == HolderOf(FlatPrefab));
		UTEST_TRUE("NC_PF saved", SavePrefab(*FlatPrefab));
		ReplacePrefab = MakePrefab(TEXT("PR"));
		UTEST_NOT_NULL("NC_PR with its holder", ReplacePrefab);
		const UObject* ReplacedNoise = PutFlatNoise(*HolderOf(ReplacePrefab), 3.0);
		UTEST_TRUE("Scenario: NC_PR's Detail.Noise has the holder as its outer", ReplacedNoise != nullptr && ReplacedNoise->GetOuter() == HolderOf(ReplacePrefab));
		UTEST_TRUE("NC_PR saved", SavePrefab(*ReplacePrefab));

		// NC_PE: a flat element of a nested array
		ElementPrefab = MakePrefab(TEXT("PE"));
		UTEST_NOT_NULL("NC_PE with its holder", ElementPrefab);
		verse::component* ElementHolder = HolderOf(ElementPrefab);
		UTEST_NOT_NULL("NC_PE's holder", ElementHolder);
		UObject* ListDetail = ReplaceObjectField("Detail", ListDetailClass, *ElementHolder);
		UTEST_NOT_NULL("NC_PE's new Detail", ListDetail);
		UTEST_TRUE("Scenario: NC_PE's new Detail holds its class defaults' two Noises", GetArrayField(*ListDetail, "Noises").Num() == 2);
		UObject* FlatElement = NewSubObject(*ElementHolder, NoiseClass);
		EditArrayField("Noises", EPropertyChangeType::ValueSet, [FlatElement](FScriptArrayHelper& Helper, const FObjectProperty& Inner) { Inner.SetObjectPropertyValue(Helper.GetRawPtr(0), FlatElement); }, *ListDetail);
		SetDouble("Frequency", 5.0, *FlatElement);
		UTEST_TRUE("Scenario: NC_PE's Detail.Noises[0] has the holder as its outer", FindElement(*ListDetail, "Noises", 0) == FlatElement && FlatElement->GetOuter() == ElementHolder);
		UTEST_TRUE("NC_PE saved", SavePrefab(*ElementPrefab));

		// NC_PD: two levels down under an object new at the prefab's level, the flat shape coming from the class default object
		const auto SetDefaultDouble = [](FName InName, double InValue, UObject& InOutObject)
		{
			CastFieldChecked<FDoubleProperty>(FindByVerseName(InOutObject.GetClass(), InName))->SetPropertyValue_InContainer(&InOutObject, InValue);
		};
		FlatDefaultNoise = NewObject<UObject>(HolderDefaults, NoiseSubClass, MakeUniqueObjectName(HolderDefaults, NoiseSubClass, TEXT("NCFlatNoise")), OriginalNoise->GetMaskedFlags(RF_Public | RF_ArchetypeObject | RF_DefaultSubObject | RF_Transactional));
		SetDefaultDouble("Frequency", 4.0, *FlatDefaultNoise);
		SetDefaultDouble("Grain", 2.0, *FlatDefaultNoise);
		NoiseField->SetObjectPropertyValue_InContainer(DetailOfDefaults, FlatDefaultNoise);
		Generated::InvalidateGeneratedStructs();
		DeepPrefab = MakePrefab(TEXT("PD"));
		UTEST_NOT_NULL("NC_PD with its holder", DeepPrefab);
		UObject* DeepDetail = GetObjectField(*HolderOf(DeepPrefab), "Detail");
		UObject* DeepNoise = DeepDetail != nullptr ? GetObjectField(*DeepDetail, "Noise") : nullptr;
		UTEST_NOT_NULL("NC_PD's Detail holds a Noise", DeepNoise);
		AddInfo(FString::Printf(TEXT("NC_PD's Detail.Noise %s: class %s, outer %s, archetype %s."), *DeepNoise->GetName(), *ShortClassName(DeepNoise->GetClass()), *GetNameSafe(DeepNoise->GetOuter()), *GetNameSafe(DeepNoise->GetArchetype())));
		if (DeepNoise->GetClass() == NoiseSubClass)
		{
			SetDouble("Grain", 7.0, *DeepNoise);
		}
		else
		{
			// Instancing did not copy the class default's object: the case then edits the field the class has
			AddInfo(TEXT("NC_PD's Detail.Noise is not the class default's entity_metadata_nested_noise_sub: Frequency 7 set instead of Grain 7."));
			SetDouble("Frequency", 7.0, *DeepNoise);
		}
		UTEST_TRUE("NC_PD saved", SavePrefab(*DeepPrefab));
		return true;
	});

	// The map
	struct FCase
	{
		const TCHAR* Name;
		UEntityPrefab* Prefab;
		bool bEditNoise;
	};
	const FCase Cases[] = {
		{ TEXT("NC_Flat_Ctrl"), FlatPrefab, false },
		{ TEXT("NC_Flat_Edit"), FlatPrefab, true },
		{ TEXT("NC_Replace_Ctrl"), ReplacePrefab, false },
		{ TEXT("NC_Replace_Edit"), ReplacePrefab, true },
		{ TEXT("NC_Elem_Ctrl"), ElementPrefab, false },
		{ TEXT("NC_Deep_Ctrl"), DeepPrefab, false },
	};
	const FString MapPath = Folder / FString::Printf(TEXT("NSP_Map_%s"), *RunId);
	UWorld* World = UEditorLoadingAndSavingUtils::NewBlankMap(/*bSaveExistingMap*/ false);
	UTEST_TRUE("Empty map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();
	verse::entity* LevelRoot = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel)->GetLevelEntity();
	RunStep(NameChain, bNameChainRuns, [&]() -> bool
	{
		for (const FCase& Case : Cases)
		{
			verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(Case.Prefab->GeneratedClass)).SetEntityName(Case.Name));
			verse::component* Holder = Instance != nullptr ? FindComponentNamed(*Instance, HolderComponentName) : nullptr;
			UTEST_NOT_NULL(*FString::Printf(TEXT("%s placed with its holder"), Case.Name), Holder);
			if (Case.bEditNoise)
			{
				UObject* Detail = GetObjectField(*Holder, "Detail");
				UObject* Noise = Detail != nullptr ? GetObjectField(*Detail, "Noise") : nullptr;
				UTEST_NOT_NULL(*FString::Printf(TEXT("%s's Detail holds a Noise"), Case.Name), Noise);
				AddInfo(FString::Printf(TEXT("%s's Detail.Noise %s has the outer %s."), Case.Name, *Noise->GetName(), *GetNameSafe(Noise->GetOuter())));
				SetDouble("Frequency", 6.0, *Noise);
			}
		}
		return true;
	});
	// NT_I: an instance of NT_P in the map, a new object in its FirstSlot
	FName InstanceFirstSlotName;
	RunStep(TwoFields, bTwoFieldsRuns, [&]() -> bool
	{
		verse::entity* Instance = UE::SceneGraphUtil::CreateEntity(UE::SceneGraphUtil::FCreateEntityParams(LevelRoot, TSubclassOf<verse::entity>(TwoFieldsPrefab->GeneratedClass)).SetEntityName(TwoFieldsInstanceName));
		verse::component* InstanceHolder = Instance != nullptr ? FindComponentNamed(*Instance, HolderComponentName) : nullptr;
		UTEST_NOT_NULL("NT_I placed with its holder", InstanceHolder);
		UObject* InstanceFirstSlot = ReplaceObjectField("FirstSlot", DetailClass, *InstanceHolder);
		UTEST_NOT_NULL("NT_I's new FirstSlot", InstanceFirstSlot);
		SetDouble("Scale", 7.0, *InstanceFirstSlot);
		InstanceFirstSlotName = InstanceFirstSlot->GetFName();
		UE_LOGF(LogTemp, Display, "[NestedSubObjectsTwoFields] NT_I's new FirstSlot: %ls (outer %ls)", *InstanceFirstSlot->GetName(), *GetNameSafe(InstanceFirstSlot->GetOuter()));
		TestTrue(*FString::Printf(TEXT("NT_I's new FirstSlot is named after its class with the first free number under NT_I's H (%s)"), *InstanceFirstSlot->GetName()), InstanceFirstSlotName.GetPlainNameString() == DetailClass->GetName() && InstanceFirstSlotName.GetNumber() == NAME_EXTERNAL_TO_INTERNAL(0));
		return true;
	});
	UTEST_TRUE("Map saved", UEditorLoadingAndSavingUtils::SaveMap(World, MapPath));
	World = GEditor->GetEditorWorldContext().World();

	// NC_PR replaces its flat Noise by a new object of the same name created inside Detail, as the details panel creates one
	RunStep(NameChain, bNameChainRuns, [&]() -> bool
	{
		verse::component* Holder = HolderOf(ReplacePrefab);
		UObject* Detail = Holder != nullptr ? GetObjectField(*Holder, "Detail") : nullptr;
		UObject* Old = Detail != nullptr ? GetObjectField(*Detail, "Noise") : nullptr;
		UTEST_NOT_NULL("NC_PR's Detail", Detail);
		UTEST_NOT_NULL("NC_PR's Detail.Noise", Old);
		UTEST_TRUE("NC_PR still holds its flat Noise", Old->GetOuter() == Holder);
		const FName OldName = Old->GetFName();
		Old->Rename(*MakeUniqueObjectName(Holder, Old->GetClass(), FName(TEXT("NCOldNoise"))).ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
		EObjectFlags Flags = Detail->GetMaskedFlags(RF_PropagateToSubObjects);
		if (Detail->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
		{
			Flags |= RF_ArchetypeObject;
		}
		UObject* InnerNoise = NewObject<UObject>(Detail, NoiseClass, OldName, Flags);
		SetObjectField("Noise", InnerNoise, *Detail);
		SetDouble("Frequency", 8.0, *InnerNoise);
		UTEST_TRUE("NC_PR saved again", SavePrefab(*ReplacePrefab));
		return true;
	});

	// NT_P: a new object in its SecondSlot, created the same way; only NT_P is saved
	RunStep(TwoFields, bTwoFieldsRuns, [&]() -> bool
	{
		verse::component* PrefabHolder = HolderOf(TwoFieldsPrefab);
		UTEST_NOT_NULL("NT_P still has its holder", PrefabHolder);
		UObject* PrefabSecondSlot = ReplaceObjectField("SecondSlot", DetailClass, *PrefabHolder);
		UTEST_NOT_NULL("NT_P's new SecondSlot", PrefabSecondSlot);
		SetDouble("Scale", 3.0, *PrefabSecondSlot);
		UE_LOGF(LogTemp, Display, "[NestedSubObjectsTwoFields] NT_P's new SecondSlot: %ls (outer %ls); NT_I's FirstSlot: %ls", *PrefabSecondSlot->GetName(), *GetNameSafe(PrefabSecondSlot->GetOuter()), *InstanceFirstSlotName.ToString());
		if (PrefabSecondSlot->GetFName() != InstanceFirstSlotName)
		{
			AddError(FString::Printf(TEXT("Scenario not reached: NT_P's new SecondSlot is named %s, NT_I's FirstSlot %s; the two fields never hold objects of one name this way."), *PrefabSecondSlot->GetName(), *InstanceFirstSlotName.ToString()));
			return false;
		}
		UTEST_TRUE("NT_P saved with its new SecondSlot", SavePrefab(*TwoFieldsPrefab));
		return true;
	});

	// Loading, and the metadata of the loaded map
	const UE::EntityMetaData::Tests::Utils::FSessionResetSpec Reset
	{
		.PackageRoots = { Folder },
	};
	UE::EntityMetaData::Tests::Utils::ResetSessionForNextStep(*this, Reset, TEXT("NestedSubObjectsPairedByName before the load"));
	World = UEditorLoadingAndSavingUtils::LoadMap(FPackageName::LongPackageNameToFilename(MapPath, FPackageName::GetMapPackageExtension()));
	UTEST_NOT_NULL("Map loaded again", World);
	UEntityWorldMetaData* WorldMetaData = UEntityWorldMetaData::Get(World);
	UTEST_NOT_NULL("World metadata", WorldMetaData);
	const FEntityMetaDataStore& Store = WorldMetaData->GetStore();
	Read::FResolvedEntityTree* Tree = UE::EntityMetaData::Tests::Utils::GetFlushedWorldTree(World);
	UTEST_NOT_NULL("The world's resolved entity tree", Tree);
	RunStep(NameChain, bNameChainRuns, [&]() -> bool
	{
		for (const FCase& Case : Cases)
		{
			const verse::entity* Loaded = FindLevelChild(*World, Case.Name);
			const verse::component* Holder = Loaded != nullptr ? FindComponentNamed(*Loaded, HolderComponentName) : nullptr;
			if (!TestNotNull(*FString::Printf(TEXT("%s loads with its holder"), Case.Name), Holder))
			{
				continue;
			}
			const FString FromLoading = DescribeObject(*Holder);
			const FEntityMetaDataId Id = Store.FindEntity(FSoftObjectPath(Loaded));
			const Read::FResolvedEntityId Entity = Id.IsSet() ? Tree->FindByStoreEntity(Id) : Read::FResolvedEntityId();
			const UE::EntityMetaData::FMetaDataUseScope UseScope;
			const FEntityMetaDataComposedRecord* Record = Entity.IsSet() ? Read::FindComposedRecord(*Tree, Entity) : nullptr;
			const FEntityMetaDataComposedComponent* Composed = Record != nullptr ? Record->Components.Find(HolderComponentName) : nullptr;
			const FString FromMetaData = Composed != nullptr && Composed->Class != nullptr ? DescribeRecorded(*Composed, *Composed->Class, FEntityMetaDataRecordPath(), Composed->Payload.GetScriptStruct(), Composed->Payload.GetMemory()) : FString(TEXT("no holder"));
			const EIssue Issues = Entity.IsSet() ? Read::GetResolvedEntityIssues(*Tree, Entity) : EIssue::None;
			const bool bAgree = FromMetaData == FromLoading;
			const bool bFlagged = EnumHasAnyFlags(Issues, EIssue::NotRepresentable);
			AddInfo(FString::Printf(TEXT("'%s': %s, %s (issues %s). Loading: %s | metadata: %s"), Case.Name, bAgree ? TEXT("agrees") : TEXT("differs"), bFlagged ? TEXT("flagged") : TEXT("not flagged"), *LexToString(Issues), *DescribeHolder(Holder), *FromMetaData));
			TestTrue(*FString::Printf(TEXT("'%s' is read from the metadata"), Case.Name), Composed != nullptr);
			if (bAgree)
			{
				TestFalse(*FString::Printf(TEXT("'%s': the metadata agrees with loading, so it is not flagged"), Case.Name), bFlagged);
			}
			else
			{
				TestTrue(*FString::Printf(TEXT("'%s': the metadata differs from loading, so the entity reads NotRepresentable"), Case.Name), bFlagged);
			}
		}
		return true;
	});
	RunStep(TwoFields, bTwoFieldsRuns, [&]() -> bool
	{
		const verse::entity* Loaded = FindLevelChild(*World, TwoFieldsInstanceName);
		const verse::component* Holder = Loaded != nullptr ? FindComponentNamed(*Loaded, HolderComponentName) : nullptr;
		UTEST_NOT_NULL("NT_I loads with its holder", Holder);
		LogLoadOrder(TEXT("NT_I"), *Holder);
		const UObject* LoadedFirstSlot = GetObjectField(*Holder, "FirstSlot");
		const UObject* LoadedSecondSlot = GetObjectField(*Holder, "SecondSlot");
		const UEntityPrefab* LoadedPrefab = LoadObject<UEntityPrefab>(nullptr, *(TwoFieldsPrefabPath + TEXT(".") + TwoFieldsPrefabName));
		const verse::component* LoadedPrefabHolder = HolderOf(LoadedPrefab);
		const UObject* LoadedPrefabSecondSlot = LoadedPrefabHolder != nullptr ? GetObjectField(*LoadedPrefabHolder, "SecondSlot") : nullptr;
		UE_LOGF(LogTemp, Display, "[NestedSubObjectsTwoFields] loaded NT_I: FirstSlot %ls, SecondSlot %ls, SecondSlot's archetype %ls, NT_P's SecondSlot %ls; %ls", *GetPathNameSafe(LoadedFirstSlot), *GetPathNameSafe(LoadedSecondSlot), *GetPathNameSafe(LoadedSecondSlot != nullptr ? LoadedSecondSlot->GetArchetype() : nullptr), *GetPathNameSafe(LoadedPrefabSecondSlot), *DescribeHolder(Holder));
		UTEST_NOT_NULL("Loading: NT_I's FirstSlot holds an object", LoadedFirstSlot);
		UTEST_NOT_NULL("Loading: NT_I's SecondSlot holds an object", LoadedSecondSlot);
		TestTrue(TEXT("Loading: NT_I's FirstSlot and SecondSlot hold one object"), LoadedFirstSlot == LoadedSecondSlot);
		TestEqual(TEXT("Loading: NT_I's FirstSlot has NT_I's Scale"), GetDoubleValue(*LoadedFirstSlot, "Scale"), 7.0);
		TestEqual(TEXT("Loading: NT_I's SecondSlot has NT_I's Scale"), GetDoubleValue(*LoadedSecondSlot, "Scale"), 7.0);
		TestTrue(TEXT("Loading: the archetype of NT_I's SecondSlot is NT_P's SecondSlot object"), LoadedPrefabSecondSlot != nullptr && LoadedSecondSlot->GetArchetype() == LoadedPrefabSecondSlot);

		const FEntityMetaDataId Id = Store.FindEntity(FSoftObjectPath(Loaded));
		const Read::FResolvedEntityId Entity = Id.IsSet() ? Tree->FindByStoreEntity(Id) : Read::FResolvedEntityId();
		const UE::EntityMetaData::FMetaDataUseScope UseScope;
		const FEntityMetaDataComposedRecord* Record = Entity.IsSet() ? Read::FindComposedRecord(*Tree, Entity) : nullptr;
		const FEntityMetaDataComposedComponent* Composed = Record != nullptr ? Record->Components.Find(HolderComponentName) : nullptr;
		const EIssue Issues = Entity.IsSet() ? Read::GetResolvedEntityIssues(*Tree, Entity) : EIssue::None;
		UTEST_NOT_NULL("NT_I's holder is read from the metadata", Composed);
		// The Scale the metadata gives the object at a field's path, or none when it gives no value there
		auto RecordedScale = [Composed, ScaleField](const FObjectProperty& InField) -> TOptional<double>
		{
			const UScriptStruct* Type = nullptr;
			const void* Value = Composed->FindSubObjectValue(InField.GetFName(), &Type);
			const FDoubleProperty* Field = Type != nullptr ? CastField<FDoubleProperty>(Type->FindPropertyByName(ScaleField->GetFName())) : nullptr;
			return Value != nullptr && Field != nullptr ? TOptional<double>(Field->GetPropertyValue_InContainer(Value)) : TOptional<double>();
		};
		const TOptional<double> RecordedFirstSlot = RecordedScale(*FirstSlotField);
		const TOptional<double> RecordedSecondSlot = RecordedScale(*SecondSlotField);
		const FString FromLoading = DescribeObject(*Holder);
		const FString FromMetaData = Composed->Class != nullptr ? DescribeRecorded(*Composed, *Composed->Class, FEntityMetaDataRecordPath(), Composed->Payload.GetScriptStruct(), Composed->Payload.GetMemory()) : FString(TEXT("no class"));
		const bool bFlagged = EnumHasAnyFlags(Issues, EIssue::NotRepresentable);
		UE_LOGF(LogTemp, Display, "[NestedSubObjectsTwoFields] NT_I (issues %ls): loading %ls | metadata %ls; metadata Scale at FirstSlot %ls, at SecondSlot %ls", *LexToString(Issues), *FromLoading, *FromMetaData, RecordedFirstSlot.IsSet() ? *FString::Printf(TEXT("%g"), RecordedFirstSlot.GetValue()) : TEXT("none"), RecordedSecondSlot.IsSet() ? *FString::Printf(TEXT("%g"), RecordedSecondSlot.GetValue()) : TEXT("none"));
		TestTrue(TEXT("Metadata: Scale 7 at FirstSlot"), RecordedFirstSlot.IsSet() && RecordedFirstSlot.GetValue() == 7.0);
		TestTrue(TEXT("Metadata: Scale 7 at SecondSlot"), RecordedSecondSlot.IsSet() && RecordedSecondSlot.GetValue() == 7.0);
		if (FromMetaData == FromLoading)
		{
			TestFalse(TEXT("NT_I: the metadata agrees with loading, so it is not flagged"), bFlagged);
		}
		else
		{
			TestTrue(*FString::Printf(TEXT("NT_I: the metadata differs from loading, so the entity reads NotRepresentable (loading %s | metadata %s)"), *FromLoading, *FromMetaData), bFlagged);
		}
		return true;
	});
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
