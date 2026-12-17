// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePersona.h"

#include "Algo/AllOf.h"
#include "AutoRTFM.h"
#include "Containers/UnrealString.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#include "HAL/IConsoleManager.h"

#include "Misc/ScopeExit.h"

#include "Policies/CondensedJsonPrintPolicy.h"

#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#include "uLang/Common/Misc/MathUtils.h"

#include "UObject/Field.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "UObject/VerseStringProperty.h"

#include "VerseContentScope.h"
#include "VerseType.h"
#include "VerseVM/VBPVMRuntimeType.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMNativeType.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseVM/VVMVersePropertyMetadata.h"
#include "VerseVM/VVMVerseStruct.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMJson.h"
#include "VerseVM/VVMPersona.h"
#include "VerseVM/VVMPersistence.h"
#include "VerseVM/VVMClass.h"
#include "VerseVM/VVMType.h"
#include "VerseVM/Inline/VVMEnterVMInline.h"

#include <cmath>
#include <limits>

static bool GVersePersonaFieldFallback = true;
static FAutoConsoleVariableRef CVarVersePersonaFieldFallback(
	TEXT("Verse.Persona.FieldFallback"),
	GVersePersonaFieldFallback,
	TEXT("When false, Persona FromJson ignores EFieldFallback::DefaultValue and fails on fields that are missing or do not parse\n"),
	ECVF_Default
);

namespace verse {
namespace {
using Persona::FCustomToJson;
using Persona::FCustomFromJson;
using namespace Verse::Persona;

template <typename T>
static FString ToString(T&& Arg)
{
	TStringBuilder<256> Builder;
	Builder << ::Forward<T>(Arg);
	return FString(Builder);
}

static const FVersePropertyMetadata* GetPropertyMetadata(FProperty* Property)
{
	const FVersePropertyMetadata* Result = nullptr;

	if (const UVerseClass* VerseClass = Cast<UVerseClass>(Property->GetOwnerStruct()))
	{
		Result = VerseClass->PropertyMetadata.Find(Property);
	}
	else if (const UVerseStruct* VerseStruct = Cast<UVerseStruct>(Property->GetOwnerStruct()))
	{
		Result = VerseStruct->PropertyMetadata.Find(Property);
	}

	return Result;
}

static FVerseIntConstraints GetIntConstraints(FInt64Property* Property)
{
	const FVersePropertyMetadata* Data = GetPropertyMetadata(Property);
	return Data ? Data->IntConstraints : FVerseIntConstraints{};
}

static FVerseDoubleConstraints GetDoubleConstraints(FDoubleProperty* Property)
{
	const FVersePropertyMetadata* Data = GetPropertyMetadata(Property);
	return Data ? Data->DoubleConstraints : FVerseDoubleConstraints{};
}

AUTORTFM_DISABLE static TSharedPtr<FJsonObject> ToJson(FCustomToJson, FProperty*, TMap<const void*, Verse::EVisitState>& VisitedObjects, FJsonObject& Defs);

bool IsMessageType(const UStruct& Struct)
{
	static FName MessagePackageName = TEXT("/Verse/_Verse/VNI/Verse");
	static FName MessageName = TEXT("Verse_message");
	if (Struct.GetFName() != MessageName)
	{
		return false;
	}
	if (Struct.GetPackage()->GetFName() != MessagePackageName)
	{
		return false;
	}
	return true;
}
	
UObject* MessageFromJson(const FJsonValue& JsonValue, const UClass& Class)
{
	if (IsMessageType(Class))
	{
		FString Arg;
		if (!JsonValue.TryGetString(Arg))
		{
			return nullptr;
		}
		static FName DefaultTextName = Verse::Names::VersePropToUEFName(TEXT("DefaultText"));
		FVerseStringProperty* DefaultTextProperty = CastField<FVerseStringProperty>(Class.FindPropertyByName(DefaultTextName));
		if (!DefaultTextProperty)
		{
			return nullptr;
		}
		FStaticConstructObjectParameters Parameters(&Class);
		Parameters.Outer = GetInstantiationOuter();
		Parameters.SetFlags = GetInstantiationFlags();
		UObject* Object = StaticConstructObject_Internal(Parameters);
		DefaultTextProperty->SetPropertyValue_InContainer(Object, TCHAR_TO_UTF8(*Arg));
		return Object;
	}
	return nullptr;
}
	
TSharedPtr<FJsonObject> MessageToJson(const UStruct& Struct)
{
	if (IsMessageType(Struct))
	{
		TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TypeString, StringString);
		return Schema;
	}

	return nullptr;
}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
static const UClass* GetObjectClass(Verse::VType& Type)
{
	Verse::VNamedType* NamedType = Type.DynamicCast<Verse::VNamedType>();
	if (!NamedType)
	{
		return nullptr;
	}
	return NamedType->GetUEType<UClass>();
}

static decltype(auto) WrapCustomFromJson(FCustomFromJson CustomFromJson)
{
	return [=](Verse::FRunningContext, const FJsonValue& JsonValue, Verse::VType& Type) -> Verse::VValue {
		const UClass* Class = GetObjectClass(Type);
		if (!Class)
		{
			return {};
		}
		UObject* Object = CustomFromJson(JsonValue, *Class);
		if (!Object)
		{
			return {};
		}
		return Object;
	};
}
#endif

AUTORTFM_DISABLE static bool ToJson(FCustomToJson CustomToJson, const UStruct& Struct, TMap<const void*, Verse::EVisitState>& VisitedObjects, FJsonObject& Defs, FJsonObject& Result)
{
	if (Verse::EVisitState* VisitState = VisitedObjects.Find(&Struct); VisitState && *VisitState == Verse::EVisitState::Visiting)
	{
		// We are in a cycle and must fail
		return false;
	}
	VisitedObjects.Add(&Struct, Verse::EVisitState::Visiting);
	ON_SCOPE_EXIT { VisitedObjects.Add(&Struct, Verse::EVisitState::Visited); };

	if (TSharedPtr<FJsonObject> OverrideObject = CustomToJson(Struct))
	{
		for (const TPair<FJsonObject::FStringType, TSharedPtr<FJsonValue>>& Field : OverrideObject->Values)
		{
			Result.SetField(Field.Key, Field.Value);
		}
		return true;
	}

	Result.SetStringField(TypeString, ObjectString);

	bool bTuple = false;
	if (const UVerseClass* VerseClass = Cast<UVerseClass>(&Struct))
	{
		if (!VerseClass->IsPersonaConstructible())
		{
			return false;
		}
		FString PackageVersePath = Verse::Names::Private::UnmangleCasedName(VerseClass->MangledPackageVersePath);
		if (VerseClass->PackageRelativeVersePath.IsEmpty())
		{
			Result.SetStringField(DescriptionString, ::MoveTemp(PackageVersePath));
		}
		else
		{
			Result.SetStringField(DescriptionString, PackageVersePath / VerseClass->PackageRelativeVersePath);
		}
	}
	else if (const UVerseStruct* VerseStruct = Cast<UVerseStruct>(&Struct))
	{
		if (!VerseStruct->IsPersonaConstructible())
		{
			return false;
		}
		if (VerseStruct->IsTuple())
		{
			bTuple = true;
		}
		else
		{
			FString Description = FString(VerseStruct->QualifiedName);
			Description.ReplaceInline(TEXT("("), TEXT(""));
			Description.ReplaceInline(TEXT(":)"), TEXT("/"));
			Result.SetStringField(DescriptionString, ::MoveTemp(Description));
		}
	}
	else
	{
		return false;
	}

	Result.SetStringField(TypeString, ObjectString);
	TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
	TArray<TSharedPtr<FJsonValue>> RequiredProperties;
	uint32 TupleField = 0;
	for (TFieldIterator<FProperty> I{&Struct}; I; ++I)
	{
		FProperty* FieldProperty = *I;

		int32 Index;
		if (bTuple && FieldProperty->GetFName().ToString().FindChar('$', Index))
		{
			// to handle empty tuples which have a 'dummy' member
			break;
		}

		FString PropertyName;
		if (bTuple)
		{
			PropertyName = FString::FromInt(TupleField);
			++TupleField;
		}
		else
		{
			PropertyName = Verse::Names::GetDecoratedName(FieldProperty);
			if (PropertyName.IsEmpty())
			{
				return false;
			}
		}
		TSharedPtr<FJsonObject> Property = verse::ToJson(CustomToJson, FieldProperty, VisitedObjects, Defs);
		if (!Property)
		{
			return false;
		}

		Verse::Persona::InjectAIDescription(FieldProperty->GetOwnerStruct(), FieldProperty, *Property);

		if (!Struct.IsA<UClass>() || FieldProperty->HasAnyPropertyFlags(CPF_RequiredParm))
		{
			RequiredProperties.Add(MakeShared<FJsonValueString>(PropertyName));
		}
		Properties->SetObjectField(::MoveTemp(PropertyName), ::MoveTemp(Property));
	}
	Result.SetObjectField(PropertiesString, ::MoveTemp(Properties));
	Result.SetArrayField(RequiredString, ::MoveTemp(RequiredProperties));
	return true;
}

static TSharedPtr<FJsonObject> ToJson(FCustomToJson CustomToJson, FProperty* Property, TMap<const void*, Verse::EVisitState>& VisitedObjects, FJsonObject& Defs)
{
	if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TypeString, BooleanString);
		return ::MoveTemp(Object);
	}
	if (FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Property))
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TypeString, NumberString);
		FVerseDoubleConstraints Constraints = GetDoubleConstraints(DoubleProperty);
		// See CFloatType::IsIntrinsicFloatType
		if (Constraints.ClampMin != -std::numeric_limits<double>::infinity())
		{
			Object->SetField(MinimumString, MakeShared<FJsonValueNumber>(Constraints.ClampMin));
		}
		if (!std::isnan(Constraints.ClampMax))
		{
			Object->SetField(MaximumString, MakeShared<FJsonValueNumber>(Constraints.ClampMax));
		}
		return ::MoveTemp(Object);		
	}
	if (const FIntProperty* IntProperty = CastField<FIntProperty>(Property))
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TypeString, IntegerString);
		Object->SetNumberField(MinimumString, INT32_MIN);
		Object->SetNumberField(MaximumString, INT32_MAX);
		return ::MoveTemp(Object);
	}
	if (FInt64Property* Int64Property = CastField<FInt64Property>(Property))
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TypeString, IntegerString);
		const FVerseIntConstraints Constraints = GetIntConstraints(Int64Property);
		if (Constraints.ClampMin)
		{
			Object->SetField(MinimumString, MakeShared<FJsonValueNumberString>(ToString(*Constraints.ClampMin)));
		}
		if (Constraints.ClampMax)
		{
			Object->SetField(MaximumString, MakeShared<FJsonValueNumberString>(ToString(*Constraints.ClampMax)));
		}
		return ::MoveTemp(Object);
	}
	if (const FVerseStringProperty* VerseStringProperty = CastField<FVerseStringProperty>(Property))
	{
		return nullptr;
	}
	if (const FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TypeString, IntegerString);
		Object->SetNumberField(MinimumString, 0);
		Object->SetNumberField(MaximumString, UINT8_MAX);
		return ::MoveTemp(Object);
	}
	if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
	{
		TSharedPtr<FJsonObject> Value = ToJson(CustomToJson, OptionalProperty->GetValueProperty(), VisitedObjects, Defs);
		if (!Value)
		{
			return nullptr;
		}
		Value->SetBoolField(NullableString, true);
		return Value;
	}
	if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
	{
		TObjectPtr<UEnum> Enum = EnumProperty->GetEnum();
		// Verse's false is an enum with a placeholder value
		if (Enum == StaticEnum<EVerseFalse>())
		{
			return nullptr;
		}
		TArray<TSharedPtr<FJsonValue>> Values;
		Values.Reserve(Enum->NumEnums());
		// Ignore the _MAX enum added by `UEnum::SetEnums`.
		for (decltype(Enum->NumEnums()) I = 1, Last = Enum->NumEnums(); I < Last; ++I)
		{
			Values.Emplace(MakeShared<FJsonValueString>(Enum->GetNameStringByIndex(I - 1)));
		}
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TypeString, StringString);
		if (UVerseEnum* VerseEnum = Cast<UVerseEnum>(Enum))
		{
			FString Description = FString(VerseEnum->QualifiedName);
			Description.ReplaceInline(TEXT("("), TEXT(""));
			Description.ReplaceInline(TEXT(":)"), TEXT("/"));
			Object->SetStringField(DescriptionString, Description);
		}
		Object->SetArrayField(EnumString, ::MoveTemp(Values));
		return ::MoveTemp(Object);
	}
	if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		if (!ToJson(CustomToJson, *ObjectProperty->PropertyClass, VisitedObjects, Defs, *Object))
		{
			return nullptr;
		}
		return ::MoveTemp(Object);
	}
	if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		if (!ToJson(CustomToJson, *StructProperty->Struct, VisitedObjects, Defs, *Object))
		{
			return nullptr;
		}
		return ::MoveTemp(Object);
	}
	if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TypeString, ArrayString);
		TSharedPtr<FJsonObject> Items = ToJson(CustomToJson, ArrayProperty->Inner, VisitedObjects, Defs);
		if (!Items)
		{
			return nullptr;
		}
		Object->SetObjectField(ItemsString, ::MoveTemp(Items));
		return ::MoveTemp(Object);
	}
	if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
	{
		TSharedPtr<FJsonObject> Key = ToJson(CustomToJson, MapProperty->KeyProp, VisitedObjects, Defs);
		if (!Key)
		{
			return nullptr;
		}
		TSharedPtr<FJsonObject> Value = ToJson(CustomToJson, MapProperty->ValueProp, VisitedObjects, Defs);
		if (!Value)
		{
			return nullptr;
		}
		TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
		Properties->SetObjectField(KeyString, ::MoveTemp(Key));
		Properties->SetObjectField(ValueString, ::MoveTemp(Value));
		TSharedRef<FJsonObject> Items = MakeShared<FJsonObject>();
		Items->SetStringField(TypeString, ObjectString);
		Items->SetObjectField(PropertiesString, ::MoveTemp(Properties));
		Items->SetArrayField(RequiredString, {MakeShared<FJsonValueString>(KeyString), MakeShared<FJsonValueString>(ValueString)});
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TypeString, ArrayString);
		Object->SetObjectField(ItemsString, ::MoveTemp(Items));
		return Object;
	}
	return nullptr;
}

static bool EveryTypeAdmitsValue(const FJsonValue& Schema)
{
	const TSharedPtr<FJsonObject>* Object = nullptr;
	// The VerseVM writes the type false as a JSON false instead of an object
	if (!Schema.TryGetObject(Object))
	{
		return false;
	}
	// An enum with no enumerators
	const TArray<TSharedPtr<FJsonValue>>* Enum = nullptr;
	if ((*Object)->TryGetArrayField(EnumString, Enum) && Enum->IsEmpty())
	{
		return false;
	}
	// An int or float range whose minimum is above its maximum
	TSharedPtr<FJsonValue> Minimum = (*Object)->TryGetField(MinimumString);
	TSharedPtr<FJsonValue> Maximum = (*Object)->TryGetField(MaximumString);
	if (Minimum && Maximum)
	{
		FString Type;
		(*Object)->TryGetStringField(TypeString, Type);
		// Int bounds are compared as int64 because a double loses precision past 2^53
		if (Type == IntegerString)
		{
			int64 Min;
			int64 Max;
			if (!Minimum->TryGetNumber(Min) || !Maximum->TryGetNumber(Max) || Min > Max)
			{
				return false;
			}
		}
		else
		{
			// Float bounds are compared in Verse's float order
			double Min;
			double Max;
			if (!Minimum->TryGetNumber(Min) || !Maximum->TryGetNumber(Max) || uLang::CMath::FloatRanking(Min) > uLang::CMath::FloatRanking(Max))
			{
				return false;
			}
		}
	}
	// The field types of a struct, class, tuple or map entry
	const TSharedPtr<FJsonObject>* Properties = nullptr;
	if ((*Object)->TryGetObjectField(PropertiesString, Properties))
	{
		for (const TPair<FJsonObject::FStringType, TSharedPtr<FJsonValue>>& Property : (*Properties)->Values)
		{
			if (!EveryTypeAdmitsValue(*Property.Value))
			{
				return false;
			}
		}
	}
	// The element type of an array, which is also how a map is written
	TSharedPtr<FJsonValue> Items = (*Object)->TryGetField(ItemsString);
	return !Items || EveryTypeAdmitsValue(*Items);
}
}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
static TSharedPtr<FJsonValue> ToJson(FCustomToJson CustomToJson, const type& Type, TMap<const void*, Verse::EVisitState>& VisitedObjects, FJsonObject& Defs)
{
	return AutoRTFM::Open([&]
	{
		using namespace Verse;
		auto ToJsonCallback = [CustomToJson](FRunningContext, VValue Value, EValueJSONFormat, TMap<const void*, EVisitState>&, uint32, FJsonObject*) -> TSharedPtr<FJsonValue> {
			VNamedType* NamedType = Value.DynamicCast<VNamedType>();
			if (!NamedType)
			{
				return nullptr;
			}
			const UStruct* Struct = NamedType->GetUEType<UStruct>();
			if (!Struct)
			{
				return nullptr;
			}
			if (TSharedPtr<FJsonObject> Override = CustomToJson(*Struct))
			{
				return MakeShared<FJsonValueObject>(Override);
			}
			return nullptr;
		};
		Verse::FRunningContext Context = Verse::FRunningContextPromise{};
		return Type.ToJSON(Context, Verse::EValueJSONFormat::Persona, VisitedObjects, ToJsonCallback, 0, &Defs);
	});
}
#endif

TOptional<string> Persona::ToJson(FCustomToJson CustomToJson, type Type)
{
	if (AutoRTFM::IsClosed())
	{
		return AutoRTFM::Open([&] { return ToJson(CustomToJson, Type); });
	}

	TMap<const void*, Verse::EVisitState> VisitedObjects;
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	TSharedRef<FJsonObject> Defs = MakeShared<FJsonObject>(); // unused atm, left in place to make re-implementing $defs/$ref easier
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	TSharedPtr<FJsonValue> Value = verse::ToJson(CustomToJson, Type, VisitedObjects, *Defs);
	if (!Value || !verse::EveryTypeAdmitsValue(*Value))
	{
		return {};
	}
	Result = Value->AsObject().ToSharedRef();
#else
	const UStruct* Struct = Type.AsUEStructNullableUnsafeDoNotUse();
	if (!Struct)
	{
		return {};
	}
	if (!verse::ToJson(CustomToJson, *Struct, VisitedObjects, *Defs, *Result) || !verse::EveryTypeAdmitsValue(FJsonValueObject(Result)))
	{
		return {};
	}
#endif
	FUtf8String String;
	auto Writer = TJsonWriterFactory<char8, TCondensedJsonPrintPolicy<char8>>::Create(&String);
	if (!FJsonSerializer::Serialize(Result, Writer))
	{
		return {};
	}
	return {{::MoveTemp(String)}};
}

TOptional<string> Persona::ToJson(type Type)
{
	return Persona::ToJson(MessageToJson, Type);
}

TOptional<string> Persona::ToJson(FCustomToJson CustomToJson, const TArray<type>& Types)
{
	if (AutoRTFM::IsClosed())
	{
		return AutoRTFM::Open([&] { return ToJson(CustomToJson, Types); });
	}

	TMap<const void*, Verse::EVisitState> VisitedObjects;
	TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
	TSharedRef<FJsonObject> Defs = MakeShared<FJsonObject>(); // unused atm, left in place to make re-implementing $defs/$ref easier
	uint32 I = 0;
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Verse::FRunningContext Context = Verse::FRunningContextPromise{};
#endif
	for (const type& Type : Types)
	{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		TSharedPtr<FJsonValue> Value = verse::ToJson(CustomToJson, Type, VisitedObjects, *Defs);
		if (!Value || !verse::EveryTypeAdmitsValue(*Value))
		{
			return {};
		}
		Properties->SetField(ToString(I), ::MoveTemp(Value));
#else
		const UStruct* Struct = Type.AsUEStructNullableUnsafeDoNotUse();
		if (!Struct)
		{
			return {};
		}
		TSharedRef<FJsonObject> Property = MakeShared<FJsonObject>();
		if (!verse::ToJson(CustomToJson, *Struct, VisitedObjects, *Defs, *Property) || !verse::EveryTypeAdmitsValue(FJsonValueObject(Property)))
		{
			return {};
		}
		Properties->SetObjectField(ToString(I), ::MoveTemp(Property));
#endif
		++I;
	}
	TSharedRef<FJsonObject> Result = MakeShared<FJsonObject>();
	Result->SetStringField(TypeString, ObjectString);
	Result->SetObjectField(PropertiesString, ::MoveTemp(Properties));
	FUtf8String String;
	auto Writer = TJsonWriterFactory<char8, TCondensedJsonPrintPolicy<char8>>::Create(&String);
	if (!FJsonSerializer::Serialize(Result, Writer))
	{
		return {};
	}
	return {{::MoveTemp(String)}};
}

TOptional<string> Persona::ToJson(const TArray<type>& Types)
{
	return Persona::ToJson(MessageToJson, Types);
}

namespace {
static bool FromJson(FCustomFromJson, const FJsonValue&, FProperty*, void*);

// Turns a zeroed value into the valid value closest to empty, or fails if there is none. A valid value is left as is
static bool MakeValueValid(FCustomFromJson CustomFromJson, FProperty* Property, void* Value)
{
	// Clamps the value into the float range
	if (FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Property))
	{
		const FVerseDoubleConstraints Constraints = GetDoubleConstraints(DoubleProperty);
		const double DoubleValue = DoubleProperty->GetPropertyValue(Value);
		if (uLang::CMath::FloatRanking(DoubleValue) < uLang::CMath::FloatRanking(Constraints.ClampMin))
		{
			DoubleProperty->SetPropertyValue(Value, Constraints.ClampMin);
		}
		else if (uLang::CMath::FloatRanking(Constraints.ClampMax) < uLang::CMath::FloatRanking(DoubleValue))
		{
			DoubleProperty->SetPropertyValue(Value, Constraints.ClampMax);
		}
	}
	// Clamps the value into the int range
	else if (FInt64Property* Int64Property = CastField<FInt64Property>(Property))
	{
		const FVerseIntConstraints Constraints = GetIntConstraints(Int64Property);
		const int64 IntValue = Int64Property->GetPropertyValue(Value);
		if (Constraints.ClampMin && *Constraints.ClampMin > IntValue)
		{
			Int64Property->SetPropertyValue(Value, *Constraints.ClampMin);
		}
		else if (Constraints.ClampMax && *Constraints.ClampMax < IntValue)
		{
			Int64Property->SetPropertyValue(Value, *Constraints.ClampMax);
		}
	}
	// Fails for an enum with no enumerators, which has no valid value
	else if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
	{
		// Only the _MAX entry that UEnum::SetEnums adds
		if (EnumProperty->GetEnum()->NumEnums() <= 1)
		{
			return false;
		}
	}
	// Replaces a null object with the one the callback makes for an empty string, as if the response had sent ""
	else if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
	{
		if (!ObjectProperty->GetObjectPropertyValue(Value))
		{
			UObject* Object = CustomFromJson(FJsonValueString(FString()), *ObjectProperty->PropertyClass);
			if (!Object || !Object->IsA(ObjectProperty->PropertyClass))
			{
				return false;
			}
			ObjectProperty->SetObjectPropertyValue(Value, Object);
		}
	}
	// For a nested struct or tuple, recurses into each of its fields
	else if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
	{
		for (TFieldIterator<FProperty> FieldIterator{StructProperty->Struct}; FieldIterator; ++FieldIterator)
		{
			if (!MakeValueValid(CustomFromJson, *FieldIterator, FieldIterator->ContainerPtrToValuePtr<void>(Value)))
			{
				return false;
			}
		}
	}
	return true;
}

static bool InvokeDefaultFactoryFunctions(const UStruct& Struct, void* Value)
{
	// A struct's default factory only sets its own fields, so the structs inside it run theirs first
	for (TFieldIterator<FStructProperty> StructPropertyIterator{&Struct}; StructPropertyIterator; ++StructPropertyIterator)
	{
		if (!InvokeDefaultFactoryFunctions(*StructPropertyIterator->Struct, StructPropertyIterator->ContainerPtrToValuePtr<void>(Value)))
		{
			return false;
		}
	}
	const UVerseStruct* VerseStruct = Cast<UVerseStruct>(&Struct);
	return !VerseStruct || VerseStruct->InvokeDefaultFactoryFunction(static_cast<uint8*>(Value));
}

// Gives a field the default Verse declares for it, or the valid value closest to empty when it has none, and logs it
static bool SetFallbackValue(
	FCustomFromJson CustomFromJson,
	const UStruct& Struct,
	FProperty* Property,
	const FString& PropertyName,
	void* Value,
	TUniquePtr<FStructOnScope>& DefaultStruct)
{
	if (!DefaultStruct)
	{
		DefaultStruct = MakeUnique<FStructOnScope>(&Struct);
		if (!InvokeDefaultFactoryFunctions(Struct, DefaultStruct->GetStructMemory()))
		{
			return false;
		}
	}
	Property->CopyCompleteValue(Value, Property->ContainerPtrToValuePtr<void>(DefaultStruct->GetStructMemory()));
	if (!MakeValueValid(CustomFromJson, Property, Value))
	{
		return false;
	}

	Verse::Persona::LogFieldFallback(PropertyName);
	return true;
}

// Whether a field of this type that is missing or fails to parse can be given its default. A class's fields can't, and
// a tuple's elements never are one by one: the field holding the tuple is given one instead.
static bool StructFallsBackPerField(const UStruct& Struct)
{
	const UVerseStruct* VerseStruct = Cast<UVerseStruct>(&Struct);
	return !Struct.IsA<UClass>() && !(VerseStruct != nullptr && VerseStruct->IsTuple());
}

static bool FromJson(FCustomFromJson CustomFromJson, const FJsonObject& JsonObject, const UStruct& Struct, void* Value)
{
	bool bTuple = false;
	if (const UVerseStruct* VerseStruct = Cast<UVerseStruct>(&Struct))
	{
		if (VerseStruct->IsTuple())
		{
			bTuple = true;
		}
		if (!VerseStruct->IsPersonaConstructible())
		{
			return false;
		}
	}
	const bool bStructFallback = !Struct.IsA<UClass>() && Verse::Persona::FieldFallbackEnabled();
	TGuardValue<bool> FieldFallbackScope(Verse::Persona::FieldFallbackEnabled(), bStructFallback);
	const bool bFieldFallback = bStructFallback && StructFallsBackPerField(Struct);
	TUniquePtr<FStructOnScope> DefaultStruct;
	uint32 TupleField = 0;
	for (TFieldIterator<FProperty> I{&Struct}; I; ++I)
	{
		FProperty* FieldProperty = *I;
		FString PropertyName = bTuple ? FString::FromInt(TupleField++) : Verse::Names::GetDecoratedName(FieldProperty);
		if (PropertyName.IsEmpty())
		{
			return false;
		}
		void* FieldValue = FieldProperty->ContainerPtrToValuePtr<void>(Value);
		if (TSharedPtr<FJsonValue> JsonValue = JsonObject.TryGetField(PropertyName))
		{
			// Ignore the CDO value if a value is provided in `JsonValues`.
			FieldProperty->DestroyValue(FieldValue);
			FieldProperty->InitializeValue(FieldValue);
			if (FromJson(CustomFromJson, *JsonValue, FieldProperty, FieldValue))
			{
				continue;
			}
		}
		// A missing class field with a default keeps the CDO value
		else if (Struct.IsA<UClass>() && !FieldProperty->HasAnyPropertyFlags(CPF_RequiredParm))
		{
			continue;
		}
		// The field did not parse or is missing, so it is given its default or the whole object fails
		if (!bFieldFallback || !SetFallbackValue(CustomFromJson, Struct, FieldProperty, PropertyName, FieldValue, DefaultStruct))
		{
			return false;
		}
	}
	return true;
}

static bool FromJson(FCustomFromJson CustomFromJson, const TArray<TSharedPtr<FJsonValue>>& JsonArray, const UStruct& Struct, void* Value)
{
	if (const UVerseStruct* VerseStruct = Cast<UVerseStruct>(&Struct); !VerseStruct || !VerseStruct->IsTuple())
	{
		return false;
	}
	decltype(JsonArray.Num()) J = 0;
	auto Last = JsonArray.Num();
	for (TFieldIterator<FProperty> I{&Struct}; I; ++I)
	{
		FProperty* FieldProperty = *I;
		bool bWasVerseName = false;
		::Verse::Names::UEPropToVerseName(FieldProperty->GetFName(), &bWasVerseName);
		if (!bWasVerseName)
		{
			continue;
		}
		if (J == Last)
		{
			return false;
		}
		void* FieldValue = FieldProperty->ContainerPtrToValuePtr<void>(Value);
		// Ignore the CDO value if a value is provided in `JsonValues`.
		FieldProperty->DestroyValue(FieldValue);
		FieldProperty->InitializeValue(FieldValue);
		if (!FromJson(CustomFromJson, *JsonArray[J], FieldProperty, FieldValue))
		{
			return false;
		}
		++J;
	}
	if (J != Last)
	{
		return false;
	}
	return true;
}

static UObject* FromJson(FCustomFromJson CustomFromJson, const FJsonObject& JsonObject, const UClass& Class)
{
	if (Class.HasAnyClassFlags(CLASS_Interface))
	{
		return nullptr;
	}
	if (const UVerseClass* VerseClass = Cast<UVerseClass>(&Class))
	{
		if (!VerseClass->IsPersonaConstructible())
		{
			return nullptr;
		}
	}
	FStaticConstructObjectParameters Parameters(&Class);
	Parameters.Outer = GetInstantiationOuter();
	Parameters.SetFlags = GetInstantiationFlags();
	UObject* Object = StaticConstructObject_Internal(Parameters);
	if (!FromJson(CustomFromJson, JsonObject, Class, Object))
	{
		return nullptr;
	}
	return Object;
}

static TOptional<FVerseValue> FromJson(FCustomFromJson CustomFromJson, const FJsonValue& JsonValue, UStruct& Struct)
{
	const TSharedPtr<FJsonObject>* JsonObject;
	if (JsonValue.TryGetObject(JsonObject))
	{
		if (const UClass* Class = Cast<UClass>(&Struct))
		{
			UObject* Object = FromJson(CustomFromJson, **JsonObject, *Class);
			if (!Object)
			{
				return {};
			}
			return FVerseValue{TNonNullPtr<UObject>{Object}};
		}
#if WITH_VERSE_BPVM
		if (UScriptStruct* ScriptStruct = Cast<UScriptStruct>(&Struct))
		{
			FVerseValue Value = FVerseValue::MakeFromRuntimeType(UE::Verse::FRuntimeTypeStruct::Get(ScriptStruct));
			if (!FromJson(CustomFromJson, **JsonObject, *ScriptStruct, Value.GetDataPointer()))
			{
				return {};
			}
			return Value;
		}
#endif
		return {};
	}
	UClass* Class = Cast<UClass>(&Struct);
	if (!Class)
	{
		return {};
	}
	UObject* Object = CustomFromJson(JsonValue, *Class);
	if (!Object)
	{
		return {};
	}
	return FVerseValue{TNonNullPtr<UObject>{Object}};
}

static bool FromJson(FCustomFromJson CustomFromJson, const FJsonValue& JsonValue, FProperty* Property, void* Value)
{
	if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
	{
		bool BoolValue;
		if (!JsonValue.TryGetBool(BoolValue))
		{
			return false;
		}
		BoolProperty->SetPropertyValue(Value, BoolValue);
		return true;
	}
	if (FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Property))
	{
		double DoubleValue;
		if (!JsonValue.TryGetNumber(DoubleValue))
		{
			return false;
		}
		int64 ValueRanking = uLang::CMath::FloatRanking(DoubleValue);
		FVerseDoubleConstraints Constraints = GetDoubleConstraints(DoubleProperty);
		int64 MinRanking = uLang::CMath::FloatRanking(Constraints.ClampMin);
		if (MinRanking > ValueRanking)
		{
			return false;
		}
		int64 MaxRanking = uLang::CMath::FloatRanking(Constraints.ClampMax);
		if (MaxRanking < ValueRanking)
		{
			return false;
		}
		DoubleProperty->SetPropertyValue(Value, DoubleValue);
		return true;
	}
	if (const FIntProperty* IntProperty = CastField<FIntProperty>(Property))
	{
		int32 Int32Value;
		if (!JsonValue.TryGetNumber(Int32Value))
		{
			return false;
		}
		IntProperty->SetPropertyValue(Value, Int32Value);
		return true;
	}
	if (FInt64Property* Int64Property = CastField<FInt64Property>(Property))
	{
		int64 Int64Value;
		if (!JsonValue.TryGetNumber(Int64Value))
		{
			return false;
		}
		FVerseIntConstraints Constraints = GetIntConstraints(Int64Property);
		if (Constraints.ClampMin)
		{
			if (*Constraints.ClampMin > Int64Value)
			{
				return false;
			}
		}
		if (Constraints.ClampMax)
		{
			if (*Constraints.ClampMax < Int64Value)
			{
				return false;
			}
		}
		Int64Property->SetPropertyValue(Value, Int64Value);
		return true;
	}
	if (const FVerseStringProperty* VerseStringProperty = CastField<FVerseStringProperty>(Property))
	{
		return false;
	}
	if (const FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
	{
		uint8 ByteValue;
		if (!JsonValue.TryGetNumber(ByteValue))
		{
			return false;
		}
		ByteProperty->SetPropertyValue(Value, ByteValue);
		return true;
	}
	if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
	{
		if (JsonValue.Type == EJson::Null)
		{
			OptionalProperty->MarkUnset(Value);
			return true;
		}
		void* OptionalValue = OptionalProperty->MarkSetAndGetInitializedValuePointerToReplace(Value);
		if (!FromJson(CustomFromJson, JsonValue, OptionalProperty->GetValueProperty(), OptionalValue))
		{
			OptionalProperty->MarkUnset(Value);
			// When defaults are being given, a bad value gives the field holding the option its default, instead of leaving it unset
			return !Verse::Persona::FieldFallbackEnabled();
		}
		return true;
	}
	if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
	{
		FString ShortName;
		if (!JsonValue.TryGetString(ShortName))
		{
			return false;
		}
		UEnum* Enum = EnumProperty->GetEnum();
		int64 EnumValue = Enum->GetValueByName(*ShortName);
		if (EnumValue == INDEX_NONE)
		{
			return false;
		}
		FNumericProperty* UnderlyingProperty = EnumProperty->GetUnderlyingProperty();
		UnderlyingProperty->SetIntPropertyValue(Value, EnumValue);
		return true;
	}
	if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
	{
		UObject* Object;
		const TSharedPtr<FJsonObject>* JsonObject;
		if (JsonValue.TryGetObject(JsonObject))
		{
			Object = FromJson(CustomFromJson, **JsonObject, *ObjectProperty->PropertyClass);
		}
		else
		{
			Object = CustomFromJson(JsonValue, *ObjectProperty->PropertyClass);
		}
		if (!Object)
		{
			return false;
		}
		ObjectProperty->SetObjectPropertyValue(Value, Object);
		return true;
	}
	if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
	{
		const TSharedPtr<FJsonObject>* JsonObject;
		if (JsonValue.TryGetObject(JsonObject))
		{
			return FromJson(CustomFromJson, **JsonObject, *StructProperty->Struct, Value);
		}
		const TArray<TSharedPtr<FJsonValue>>* JsonArray;
		if (JsonValue.TryGetArray(JsonArray))
		{
			return FromJson(CustomFromJson, *JsonArray, *StructProperty->Struct, Value);
		}
		return false;
	}
	if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
	{
		const TArray<TSharedPtr<FJsonValue>>* JsonArray;
		if (!JsonValue.TryGetArray(JsonArray))
		{
			return false;
		}
		FScriptArrayHelper ArrayHelper{ArrayProperty, Value};
		FProperty* InnerProperty = ArrayProperty->Inner;
		for (const TSharedPtr<FJsonValue>& ElementJsonValue : *JsonArray)
		{
			int32 Index = ArrayHelper.AddValue();
			if (!FromJson(CustomFromJson, *ElementJsonValue, InnerProperty, ArrayHelper.GetRawPtr(Index)))
			{
				return false;
			}
		}
		return true;
	}
	if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
	{
		const TArray<TSharedPtr<FJsonValue>>* JsonArray;
		if (!JsonValue.TryGetArray(JsonArray))
		{
			return false;
		}
		FScriptMapHelper MapHelper{MapProperty, Value};
		FProperty* KeyProperty = MapProperty->KeyProp;
		FProperty* ValueProperty = MapProperty->ValueProp;
		for (const TSharedPtr<FJsonValue>& ElementJsonValue : *JsonArray)
		{
			const TSharedPtr<FJsonObject>* JsonObject;
			if (!ElementJsonValue->TryGetObject(JsonObject))
			{
				return false;
			}
			TSharedPtr<FJsonValue> KeyValue = (*JsonObject)->TryGetField(KeyString);
			if (!KeyValue)
			{
				return false;
			}
			TSharedPtr<FJsonValue> ValueValue = (*JsonObject)->TryGetField(ValueString);
			if (!ValueValue)
			{
				return false;
			}
			int32 Index = MapHelper.AddDefaultValue_Invalid_NeedsRehash();
			{
				// A key that doesn't parse is never given a default, since two broken keys could become the same default and collide
				TGuardValue<bool> KeyFallbackScope(Verse::Persona::FieldFallbackEnabled(), false);
				if (!FromJson(CustomFromJson, *KeyValue, KeyProperty, MapHelper.GetKeyPtr(Index)))
				{
					return false;
				}
			}
			if (!FromJson(CustomFromJson, *ValueValue, ValueProperty, MapHelper.GetValuePtr(Index)))
			{
				return false;
			}
		}
		MapHelper.Rehash();
		return true;
	}
	return false;
}
}

bool Persona::FallsBackPerField(type Type)
{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	return GVersePersonaFieldFallback && Verse::Persona::FallsBackPerField(Type);
#else
	const UStruct* Struct = Type.AsUEStructNullableUnsafeDoNotUse();
	return GVersePersonaFieldFallback && Struct != nullptr && StructFallsBackPerField(*Struct);
#endif
}

TOptional<FVerseValue> Persona::FromJson(FCustomFromJson CustomFromJson, const string& Arg, type Type, EFieldFallback FieldFallback)
{
	TSharedPtr<FJsonValue> JsonValue;
	auto JsonReader = TJsonReaderFactory<char8>::CreateFromView(VerseStringToFUtf8StringView(Arg));
	if (!FJsonSerializer::Deserialize(JsonReader, JsonValue, FJsonSerializer::EFlags::StoreNumbersAsStrings))
	{
		return {};
	}
	const bool bFieldFallback = FieldFallback == EFieldFallback::DefaultValue && GVersePersonaFieldFallback;
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Verse::FRunningContext Context = Verse::FRunningContextPromise{};
	Verse::VValue Value;
	AutoRTFM::Open([&] {
		// Each call uses its own mode, not the one of an outer call still running on this thread
		TGuardValue<bool> FieldFallbackScope(Verse::Persona::FieldFallbackEnabled(), bFieldFallback);
		Context.EnterVM([&] {
			Value = Type.FromJSON(
				Context,
				*JsonValue,
				Verse::EValueJSONFormat::Persona,
				WrapCustomFromJson(CustomFromJson));
		});
	});
	if (!Value)
	{
		return {};
	}
	return FVerseValue(Value);
#else
	TGuardValue<bool> FieldFallbackScope(Verse::Persona::FieldFallbackEnabled(), bFieldFallback);
	UStruct* Struct = Type.AsUEStructNullableUnsafeDoNotUse();
	if (!Struct)
	{
		return {};
	}
	return verse::FromJson(CustomFromJson, *JsonValue, *Struct);
#endif
}

TOptional<FVerseValue> Persona::FromJson(const string& Arg, type Type)
{
	return Persona::FromJson(MessageFromJson, Arg, Type);
}

TOptional<TArray<TOptional<FVerseValue>>> Persona::FromJson(FCustomFromJson CustomFromJson, const string& Arg, const TArray<type>& Types, EFieldFallback FieldFallback)
{
	TSharedPtr<FJsonValue> JsonValue;
	auto JsonReader = TJsonReaderFactory<char8>::CreateFromView(VerseStringToFUtf8StringView(Arg));
	if (!FJsonSerializer::Deserialize(JsonReader, JsonValue, FJsonSerializer::EFlags::StoreNumbersAsStrings))
	{
		return {};
	}
	const TSharedPtr<FJsonObject>* JsonObject;
	if (!JsonValue->TryGetObject(JsonObject))
	{
		return {};
	}
	TArray<TOptional<FVerseValue>> Result;
	Result.SetNum(Types.Num());
	const bool bFieldFallback = FieldFallback == EFieldFallback::DefaultValue && GVersePersonaFieldFallback;
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Verse::FRunningContext Context = Verse::FRunningContextPromise{};
#endif
	TArray<bool> Seen;
	Seen.Init(false, Types.Num());
	for (auto&& [FieldName, FieldJsonValue] : (*JsonObject)->Values)
	{
		// A field name is a decimal index: ASCII digits only, so no sign, whitespace or radix prefix,
		// and leading zeros don't make it octal. Atoi64 saturates on overflow, so the range check
		// also rejects names too large for an int64.
		if (FieldName.IsEmpty() || !Algo::AllOf(FieldName.ToView(), [](TCHAR Char) { return Char >= TEXT('0') && Char <= TEXT('9'); }))
		{
			continue;
		}
		const int64 Index = FCString::Atoi64(*FieldName);
		if (Index >= Types.Num())
		{
			continue;
		}
		const auto I = static_cast<decltype(Types.Num())>(Index);
		// Leading zeros give an index several names, so a second value for one element is an error
		// rather than a race on map iteration order.
		if (Seen[I])
		{
			Result[I].Reset();
			continue;
		}
		Seen[I] = true;
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		Verse::VValue Value;
		AutoRTFM::Open([&] {
			// Each call uses its own mode, not the one of an outer call still running on this thread
			TGuardValue<bool> FieldFallbackScope(Verse::Persona::FieldFallbackEnabled(), bFieldFallback);
			Context.EnterVM([&] {
				Value = Types[I].FromJSON(
					Context,
					*FieldJsonValue,
					Verse::EValueJSONFormat::Persona,
					WrapCustomFromJson(CustomFromJson));
			});
		});
		if (Value)
		{
			Result[I] = FVerseValue(Value);
		}
#else
		TGuardValue<bool> FieldFallbackScope(Verse::Persona::FieldFallbackEnabled(), bFieldFallback);
		if (UStruct* Struct = Types[I].AsUEStructNullableUnsafeDoNotUse())
		{
			if (TOptional<FVerseValue> FieldValue = verse::FromJson(CustomFromJson, *FieldJsonValue, *Struct))
			{
				Result[I] = ::MoveTemp(FieldValue);
			}
		}
#endif
	}
	return ::MoveTemp(Result);
}

TOptional<TArray<TOptional<FVerseValue>>> Persona::FromJson(const string& Arg, const TArray<type>& Types)
{
	return Persona::FromJson(MessageFromJson, Arg, Types);
}

TOptional<FVerseValue> Persona::Cast(const FVerseValue& Arg, type Type)
{
	if (Type.IsParametric())
	{
		return {};
	}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	Verse::VCell* Cell = Arg.GetValue().ExtractCell();
	if (!Cell)
	{
		return {};
	}

	Verse::VType* ArgType = Cell->GetEmergentType()->Type.Get();
	if (!ArgType || !Type.IsSubtype(*ArgType))
	{
		return {};
	}
	return Arg;
#else
	UStruct* Struct = Type.AsUEStructNullableUnsafeDoNotUse();
	if (!Struct)
	{
		return {};
	}
	const UE::Verse::FRuntimeType& RuntimeType = Arg.GetType();
	if (const UClass* Class = Cast<UClass>(Struct))
	{
		if (&RuntimeType != &UE::Verse::FRuntimeTypeObject::Get())
		{
			return {};
		}
		TNonNullPtr<UObject> Object = Arg.AsUObjectChecked();
		if (!Object->IsA(Class))
		{
			return {};
		}
		return Arg;
	}
	if (UScriptStruct* ScriptStruct = Cast<UScriptStruct>(Struct))
	{
		if (&RuntimeType != &UE::Verse::FRuntimeTypeStruct::Get(ScriptStruct))
		{
			return {};
		}
		return Arg;
	}
	return {};
#endif
}
}
