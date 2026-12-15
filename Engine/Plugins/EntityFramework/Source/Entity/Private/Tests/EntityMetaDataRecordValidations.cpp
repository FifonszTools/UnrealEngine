// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*
 * The record validations registry, the validation of the generated structs and the transform component's record rules validation, which
 * SceneGraph.EditorWorkflows.EntityMetaData.RecordValidations runs (RunRecordValidations). Compiled only with the automation tests: no
 * product code runs a validation.
 */

#include "MetaData/Tests/EntityMetaDataRecordValidations.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructs.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsPrivate.h"

#if WITH_EDITORONLY_DATA && WITH_DEV_AUTOMATION_TESTS

#include "Assets/AssetTypes.h"
#include "MetaData/Record/EntityMetaDataRecord.h"
#include "MetaData/LoadingRules/EntityMetaDataRecordLoadingRules.h"
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "HAL/IConsoleManager.h"
#include "UObject/CoreRedirects.h"
#include "UObject/TextProperty.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"
#include "MetaData/Rules/EntityMetaDataRecordRules.h"
#include "MetaData/Tests/EntityMetaDataTestHooks.h"
#include "MetaData/GeneratedStructs/EntityMetaDataGeneratedStructsInvalidation.h"
#include "MetaData/Record/EntityMetaDataComponentLevel.h"
#include "MetaData/Record/EntityMetaDataRecordPath.h"
#include "TransformEntityComponent.h"
#include "UObject/PackageStructuredMetadata.h"
#include "UObject/PropertyOptional.h"

namespace UE::EntityMetaData
{

/**
 * Whether InProperty holds a text, directly or inside a container, an option or a struct: a record's bytes refuse a text (FRecordBytesArchive), since
 * read back without its package it would not be the text loading gives (the package's localization namespace, string tables).
 */
static bool HoldsText(const FProperty& InProperty)
{
	if (CastField<FTextProperty>(&InProperty) != nullptr)
	{
		return true;
	}
	if (const FArrayProperty* Array = CastField<FArrayProperty>(&InProperty))
	{
		return HoldsText(*Array->Inner);
	}
	if (const FSetProperty* Set = CastField<FSetProperty>(&InProperty))
	{
		return HoldsText(*Set->ElementProp);
	}
	if (const FMapProperty* Map = CastField<FMapProperty>(&InProperty))
	{
		return HoldsText(*Map->KeyProp) || HoldsText(*Map->ValueProp);
	}
	if (const FOptionalProperty* Optional = CastField<FOptionalProperty>(&InProperty))
	{
		return HoldsText(*Optional->GetValueProperty());
	}
	if (const FStructProperty* Struct = CastField<FStructProperty>(&InProperty); Struct != nullptr && Struct->Struct != nullptr)
	{
		for (TFieldIterator<FProperty> It(Struct->Struct); It; ++It)
		{
			if (HoldsText(**It))
			{
				return true;
			}
		}
	}
	return false;
}

/** Checks that a generated struct is one a free struct can hold: no object reference and nothing SerializeStruct refuses, at any depth. */
static void ValidateType(const UScriptStruct& InType, const FString& InContext, TArray<FString>& OutErrors)
{
	for (TFieldIterator<FProperty> It(&InType); It; ++It)
	{
		if (HoldsText(**It))
		{
			OutErrors.Add(FString::Printf(TEXT("%s.%s holds a text, which a record's bytes refuse"), *InContext, *It->GetName()));
		}
		const FStructProperty* StructProperty = CastField<FStructProperty>(*It);
		const bool bGeneratedMember = StructProperty != nullptr && StructProperty->Struct != nullptr && Generated::IsGeneratedStruct(*StructProperty->Struct);
		if (bGeneratedMember)
		{
			ValidateType(*StructProperty->Struct, InContext + TEXT(".") + It->GetName(), OutErrors);
			continue;
		}
		// A soft object reference is held as a path in the record's asset paths (MakeField)
		if (Generated::Private::HoldsObjectReference(**It) && CastField<FSoftObjectProperty>(*It) == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("%s.%s (%s) holds an object reference"), *InContext, *It->GetName(), *It->GetCPPType()));
		}
		if (It->HasAnyPropertyFlags(CPF_PersistentInstance | CPF_ExperimentalExternalObjects))
		{
			OutErrors.Add(FString::Printf(TEXT("%s.%s is instanced or external, which a free struct cannot hold"), *InContext, *It->GetName()));
		}
	}
	if (InType.StructFlags & STRUCT_Immutable)
	{
		OutErrors.Add(FString::Printf(TEXT("%s is immutable"), *InContext));
	}
}

/**
 * Checks the generated struct of the object of InClass at InSubObjectPropertyPath against the record rules: every recorded property has its field
 * (a subobject field the struct of the subobject the header names there, if any; an array of subobjects its element list), is editable,
 * is no hard reference to an object that is not a subobject, and is found again from its Verse name (Rules::FindPropertyByVerseName of
 * Rules::GetVerseNameOfRecordKey). Then each subobject below, recursively.
 */
static void ValidateGeneratedStruct(const UClass& InComponentClass, const FEntityMetaDataComponentHeader& InHeader, const UClass& InClass, const FEntityMetaDataRecordPath& InSubObjectPropertyPath, const UScriptStruct& InType, TArray<FString>& OutErrors)
{
	const Rules::FComponentRecordRulesFactory* MakeRules = nullptr;
	Rules::FindComponentRecordRulesClass(InComponentClass, &MakeRules);
	const UObject* ComponentDefaults = InComponentClass.GetDefaultObject();
	const TOptional<Rules::FComponentRecordRules> RecordRules = (MakeRules != nullptr && ComponentDefaults != nullptr) ? TOptional<Rules::FComponentRecordRules>((*MakeRules)(*ComponentDefaults)) : TOptional<Rules::FComponentRecordRules>();
	const UObject* ClassDefaults = InClass.GetDefaultObject();

	const TArray<const FProperty*> Recorded = Generated::GetRecordedProperties(InComponentClass, InClass, InSubObjectPropertyPath);
	for (const FProperty* Property : Recorded)
	{
		// A record keeps the editable values its level saved without recording them, to notice when the rules start recording one
		// (FEntityMetaDataSavedComponentHeader::UnrecordedSavedValues); a property the rules record must be one of those, unless the
		// rules explicitly opt it out (e.g. mesh_component::Mesh). The asset path is recorded in every record written since the first.
		const bool bAllowedNonEditable = RecordRules.IsSet() && RecordRules->AllowNonEditable && ClassDefaults != nullptr && RecordRules->AllowNonEditable(*ClassDefaults, *Property);
		if (!Property->HasAnyPropertyFlags(CPF_Edit) && Property->GetFName() != Generated::GetAssetPathFieldName() && !bAllowedNonEditable)
		{
			OutErrors.Add(FString::Printf(TEXT("%s.%s is recorded but not editable: records written before the rules recorded it could not tell a value saved for it"), *InClass.GetName(), *Property->GetName()));
		}
		// A property its package does not save is not what loading gives: a record of it could not match loading
		if (Property->HasAnyPropertyFlags(CPF_Transient | CPF_SkipSerialization))
		{
			OutErrors.Add(FString::Printf(TEXT("%s.%s is recorded but its package does not save it (transient or skipped from serialization)"), *InClass.GetName(), *Property->GetName()));
		}
		// A hard reference to an object that is not a subobject would be held as that object's path, which the package saves only as an
		// import: what a record references must be in its package's tables, and the record does not store an import's names yet
		// @todo_sg_metadata: store such a reference as the names of its import, should a rule need one.
		if (CastField<FObjectPropertyBase>(Property) != nullptr && CastField<FSoftObjectProperty>(Property) == nullptr && !Generated::IsSubObjectField(InClass, *Property) && !Generated::IsSubObjectArrayField(InClass, *Property))
		{
			OutErrors.Add(FString::Printf(TEXT("%s.%s (%s) is recorded but is a reference to an object that is not a subobject, which could be in another package: a record would hold its path, which its package saves only as an import"), *InClass.GetName(), *Property->GetName(), *Property->GetCPPType()));
		}
		// A record key is read back by its Verse name (readers, payload mappings): the Verse name of the key must find the property again,
		// for an accessor's backing property as for a plain one (GetVerseNameOfRecordKey and FindPropertyByVerseName are inverses)
		const FName VerseName = Rules::GetVerseNameOfRecordKey(Property->GetFName());
		const FProperty* FoundAgain = Rules::FindPropertyByVerseName(InClass, VerseName);
		if (FoundAgain != Property)
		{
			OutErrors.Add(FString::Printf(TEXT("%s.%s is recorded, but its Verse name '%s' finds %s"), *InClass.GetName(), *Property->GetName(), *VerseName.ToString(), FoundAgain != nullptr ? *FString::Printf(TEXT("another property, %s"), *FoundAgain->GetName()) : TEXT("no property")));
		}
		const FProperty* Field = InType.FindPropertyByName(Property->GetFName());
		if (Generated::IsSubObjectField(InClass, *Property))
		{
			const FEntityMetaDataRecordPath ChildPath = InSubObjectPropertyPath.Join(Property->GetFName());
			const UClass* ChildClass = InHeader.FindSubObjectClass(ChildPath);
			const FStructProperty* StructField = CastField<FStructProperty>(Field);
			if (ChildClass == nullptr)
			{
				continue;
			}
			if (StructField == nullptr || StructField->Struct == nullptr)
			{
				OutErrors.Add(FString::Printf(TEXT("%s.%s holds a subobject but has no value field in the generated struct"), *InClass.GetName(), *Property->GetName()));
				continue;
			}
			ValidateGeneratedStruct(InComponentClass, InHeader, *ChildClass, ChildPath, *StructField->Struct, OutErrors);
			continue;
		}
		if (Field == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("%s.%s (%s) is recorded but has no field in the generated struct"), *InClass.GetName(), *Property->GetName(), *Property->GetCPPType()));
		}
	}
}

/**
 * Generates the types of every component class with record rules, for the subobjects its class default object holds, and checks each:
 * every recorded property has its field at every depth, no object reference survives, and nothing in it is refused by SerializeStruct.
 * Registered as the record validation named GetGeneratedRecordStructsValidationName.
 */
static void ValidateGeneratedStructs(TArray<FString>& OutErrors)
{
	const TArray<const UClass*> RulesClasses = Rules::GetComponentRecordRulesClasses();
	for (TObjectIterator<UClass> It; It; ++It)
	{
		const UClass& Class = **It;
		if (Class.HasAnyClassFlags(CLASS_NewerVersionExists | CLASS_Deprecated) || Class.GetPackage() == GetTransientPackage() || Class.GetName().StartsWith(TEXT("SKEL_")) || Class.GetName().StartsWith(TEXT("REINST_")))
		{
			continue;
		}
		if (!RulesClasses.ContainsByPredicate([&Class](const UClass* RulesClass) { return Class.IsChildOf(RulesClass); }))
		{
			continue;
		}
		const Record::FComponentLevel* Defaults = Record::GetDefaultsLevel(Class);
		const FEntityMetaDataComponentHeader* Header = Defaults != nullptr ? Defaults->Header.GetPtrOrNull() : nullptr;
		const UScriptStruct* Payload = Defaults != nullptr ? Defaults->Payload.GetScriptStruct() : nullptr;
		if (Header == nullptr || Payload == nullptr)
		{
			OutErrors.Add(FString::Printf(TEXT("%s: no generated payload struct"), *Class.GetPathName()));
			continue;
		}
		ValidateType(*Payload, Class.GetName() + TEXT(" payload"), OutErrors);
		ValidateGeneratedStruct(Class, *Header, Class, FEntityMetaDataRecordPath(), *Payload, OutErrors);
	}
}

namespace Rules
{

static const bool bValidationRegistered = []()
{
	RegisterRecordValidation(GetGeneratedRecordStructsValidationName(), &ValidateGeneratedStructs);
	return true;
}();

static const bool bTransformValidationRegistered = []()
{
	// The local transform is recorded by name, so nothing but this validation checks that the property still exists and can be held by a record.
	Rules::RegisterRecordValidation(Rules::GetTransformComponentRecordValidationName(), [](TArray<FString>& OutErrors)
	{
		const FProperty* Property = Rules::FindPropertyByVerseName(*verse::transform_component::StaticClass(), verse::transform_component::GetLocalTransformVerseName());
		if (Property == nullptr || !Generated::CanHoldProperty(*verse::transform_component::StaticClass(), *Property))
		{
			OutErrors.Add(FString::Printf(TEXT("transform_component local transform property '%s' is %s"), *verse::transform_component::GetLocalTransformVerseName().ToString(), Property == nullptr ? TEXT("not found") : TEXT("not recordable")));
		}

		// The origin property is found by name too. The reader knows whether the origin is set only through the unrecorded saved values,
		// which list editable saved properties alone, so the origin property must stay one
		const FProperty* Origin = Rules::FindPropertyByVerseName(*verse::transform_component::StaticClass(), verse::transform_component::GetOriginVerseName());
		if (Origin == nullptr || !Origin->HasAnyPropertyFlags(CPF_Edit) || Origin->HasAnyPropertyFlags(CPF_Transient | CPF_SkipSerialization | CPF_Deprecated))
		{
			OutErrors.Add(FString::Printf(TEXT("transform_component origin property '%s' is %s"), *verse::transform_component::GetOriginVerseName().ToString(), Origin == nullptr ? TEXT("not found") : TEXT("not an editable saved property")));
		}
	});
	return true;
}();

} // namespace Rules

FName Rules::GetGeneratedRecordStructsValidationName()
{
	static const FName Name(TEXT("GeneratedRecordStructs"));
	return Name;
}

FName Rules::GetTransformComponentRecordValidationName()
{
	static const FName Name(TEXT("TransformComponentRecordRules"));
	return Name;
}

static TMap<FName, Rules::FRecordValidation>& GetRegisteredValidations()
{
	static TMap<FName, Rules::FRecordValidation> Validations;
	return Validations;
}

void Rules::RegisterRecordValidation(FName InName, FRecordValidation InValidation)
{
	GetRegisteredValidations().Add(InName, MoveTemp(InValidation));
}

void Rules::RunRecordValidations(TMap<FName, TArray<FString>>& OutErrorsByValidation)
{
	// The validations read defaults levels and generated structs: nothing frees them while they run
	const FMetaDataUseScope UseScope;
	OutErrorsByValidation.Reset();
	for (const TPair<FName, FRecordValidation>& Pair : GetRegisteredValidations())
	{
		TArray<FString>& Errors = OutErrorsByValidation.Add(Pair.Key);
		Pair.Value(Errors);
	}
}

} // namespace UE::EntityMetaData

#endif // WITH_EDITORONLY_DATA && WITH_DEV_AUTOMATION_TESTS
