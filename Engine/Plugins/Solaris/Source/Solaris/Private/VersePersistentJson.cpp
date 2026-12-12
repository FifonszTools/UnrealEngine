// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePersistentJson.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"

#include "ISolarisModule.h"
#include "SolarisCVars.h"

#include "UObject/Class.h"
#include "UObject/CoreRedirects.h"
#include "UObject/Package.h"
#include "UObject/PropertyOptional.h"
#include "UObject/VerseStringProperty.h"
#include "UObject/VerseValueProperty.h"

#include "AutoRTFM.h"
#include "VerseString.h"

#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseVM/Inline/VVMClassInline.h"
#include "VerseVM/Inline/VVMNativeConstructorWrapperInline.h"
#include "VerseVM/Inline/VVMObjectInline.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/Inline/VVMValueObjectInline.h"
#include "VerseVM/VVMEnumeration.h"
#include "VerseVM/VVMFloatType.h"
#include "VerseVM/VVMHeapInt.h"
#include "VerseVM/VVMInstantiationContext.h"
#include "VerseVM/VVMIntType.h"
#include "VerseVM/VVMLog.h"
#include "VerseVM/VVMJson.h"
#include "VerseVM/VVMPersistence.h"
#include "VerseVM/VVMNativeConstructorWrapper.h"
#include "VerseVM/VVMObject.h"
#include "VerseVM/VVMPlaceholder.h"
#include "VerseVM/VVMUniqueString.h"
#include "VerseVM/VVMValueObject.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseStruct.h"

namespace Verse {

static bool TryGetUtf8String(const FJsonValue& JsonValue, FUtf8String& StringValue)
{
	if (JsonValue.TryGetUtf8String(StringValue))
	{
		return true;
	}
	const TSharedPtr<FJsonObject>* JsonObject;
	if (JsonValue.TryGetObject(JsonObject))
	{
		TUtf8StringBuilder<64> Builder;
		auto&& JsonValues = (*JsonObject)->Values;
		for (auto&& [FieldKey, FieldJsonValue] : JsonValues)
		{
			// A dummy padding field implies an empty tuple.
			int32 Index;
			if (FStringView(FieldKey).FindChar('$', Index))
			{
				if (JsonValues.Num() != 1)
				{
					// The padding marker should be the only field in the object.
					return false;
				}
				return true;
			}
			uint8 ByteValue;
			if (!FieldJsonValue->TryGetNumber(ByteValue))
			{
				return false;
			}
			Builder.AppendChar(static_cast<UTF8CHAR>(ByteValue));
		}
		StringValue = Builder;
		return true;
	}
	const TArray<TSharedPtr<FJsonValue>>* JsonArray;
	if (JsonValue.TryGetArray(JsonArray))
	{
		TUtf8StringBuilder<64> Builder;
		for (const TSharedPtr<FJsonValue>& ElementJsonValue : *JsonArray)
		{
			uint8 ByteValue;
			if (!ElementJsonValue->TryGetNumber(ByteValue))
			{
				return false;
			}
			Builder.AppendChar(static_cast<UTF8CHAR>(ByteValue));
		}
		StringValue = Builder;
		return true;
	}
	return false;
}

static FString GenerateFullEnumName(const FEnumProperty* EnumProperty, const void* Value)
{
	const FNumericProperty* UnderlyingProperty = EnumProperty->GetUnderlyingProperty();
	int64 UnderlyingValue = UnderlyingProperty->GetSignedIntPropertyValue(Value);
	UEnum* Enum = EnumProperty->GetEnum();
	FString Name = Enum->GetNameStringByValue(UnderlyingValue);
	return Enum->GenerateFullEnumName(*Name);
}

bool IsTupleStruct(const UStruct* Struct)
{
	const UVerseStruct* VerseStruct = Cast<UVerseStruct>(Struct);
	return VerseStruct && VerseStruct->IsTuple();
}

static bool IsVerseVector3(const UStruct* Struct)
{
	return Struct->GetPathName() == TEXT("/VerseSpatialMath/_Verse/VNI/VerseSpatialMath.SpatialMath_vector3");
}

static TOptional<FString> PropertyToShortName(const FProperty* Property)
{
	return PropertyNameToShortName(Property->GetName());
}

static bool IsStructPaddingDummy(const FProperty* Property)
{
	static FName StructPaddingDummyName{TEXT("$StructPaddingDummy")};
	return Property->GetFName() == StructPaddingDummyName;
}

// Padding is not data. Editor-only data would make a value saved in the editor differ from the same value saved by a cooked server,
// and the VerseVM leaves it out too.
static bool IsSkippedField(const FProperty* Property)
{
	return IsStructPaddingDummy(Property) || Property->IsEditorOnlyProperty();
}

FPersistentContext MakePersistentContext()
{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	return FPersistentContext{FRunningContextPromise{}};
#else
	return FPersistentContext{};
#endif
}

AUTORTFM_DISABLE_IF(WITH_VERSE_VM) static bool ToPersistentJson(
	FPersistentContext Context,
	const UStruct* Struct,
	void* Value,
	FJsonObject& JsonObject)
{
	for (TFieldIterator<FProperty> I{Struct}; I; ++I)
	{
		FProperty* FieldProperty = *I;
		check(FieldProperty != nullptr);
		if (IsSkippedField(FieldProperty))
		{
			continue;
		}
		void* FieldValue = FieldProperty->ContainerPtrToValuePtr<void>(Value);
		TSharedPtr<FJsonValue> FieldJsonValue = ToPersistentJson(Context, FieldProperty, FieldValue);
		if (!FieldJsonValue)
		{
			return false;
		}
		TOptional<FString> ShortName = PropertyToShortName(FieldProperty);
		if (!ShortName)
		{
			return false;
		}
		JsonObject.SetField(ShortNameToFieldName(::MoveTemp(*ShortName)), ::MoveTemp(FieldJsonValue));
	}
	return true;
}

TSharedPtr<FJsonObject> ObjectToPersistentJson(FPersistentContext Context, UObject* Object)
{
	FPersistentClassCacheScope ClassCacheScope;
	TSharedRef<FJsonObject> JsonObject = MakeShared<FJsonObject>();
	UClass* Class = Object->GetClass();
	JsonObject->SetField(Persistence::ClassNameKey, MakeShared<FJsonValueString>(GetPersistentClassName(*Class)));
	if (!ToPersistentJson(Context, Class, Object, *JsonObject))
	{
		return nullptr;
	}
	return JsonObject;
}

AUTORTFM_DISABLE_IF(WITH_VERSE_VM) static TSharedPtr<FJsonValue> ObjectToPersistentJson(
	FPersistentContext Context,
	const FObjectProperty* Property,
	const void* Value)
{
	UObject* Object = Property->GetObjectPropertyValue(Value);
	if (!Object)
	{
		return nullptr;
	}
	TSharedPtr<FJsonObject> JsonObject = ObjectToPersistentJson(Context, Object);
	if (!JsonObject)
	{
		return nullptr;
	}
	return MakeShared<FJsonValueObject>(::MoveTemp(JsonObject));
}

AUTORTFM_DISABLE_IF(WITH_VERSE_VM) static TSharedPtr<FJsonValue> StructToPersistentJson(
	FPersistentContext Context,
	const FStructProperty* Property,
	void* Value)
{
	const UStruct* Struct = Property->Struct;
	if (!Struct)
	{
		return nullptr;
	}
	if (IsTupleStruct(Struct))
	{
		TArray<TSharedPtr<FJsonValue>> JsonArray;
		bool bEmpty = true;
		bool bAllChar = true;
		TUtf8StringBuilder<64> Builder;
		for (TFieldIterator<FProperty> I{Struct}; I; ++I)
		{
			FProperty* FieldProperty = *I;
			check(FieldProperty != nullptr);
			if (IsStructPaddingDummy(FieldProperty))
			{
				continue;
			}
			bEmpty = false;
			void* FieldValue = FieldProperty->ContainerPtrToValuePtr<void>(Value);
			if (FByteProperty* FieldByteProperty = CastField<FByteProperty>(FieldProperty))
			{
				if (bAllChar)
				{
					Builder.AppendChar(static_cast<UTF8CHAR>(FieldByteProperty->GetPropertyValue(FieldValue)));
				}
			}
			else
			{
				bAllChar = false;
			}
			TSharedPtr<FJsonValue> FieldJsonValue = ToPersistentJson(Context, FieldProperty, FieldValue);
			if (!FieldJsonValue)
			{
				return nullptr;
			}
			JsonArray.Emplace(::MoveTemp(FieldJsonValue));
		}
		if (!bEmpty && bAllChar)
		{
			return MakeShared<FJsonValueString>(FString(Builder));
		}
		return MakeShared<FJsonValueArray>(::MoveTemp(JsonArray));
	}
	TSharedRef<FJsonObject> JsonObject = MakeShared<FJsonObject>();
	if (!ToPersistentJson(Context, Struct, Value, *JsonObject))
	{
		return nullptr;
	}
	return MakeShared<FJsonValueObject>(::MoveTemp(JsonObject));
}

AUTORTFM_DISABLE_IF(WITH_VERSE_VM) static TSharedPtr<FJsonValue> ArrayToPersistentJson(
	FPersistentContext Context,
	const FArrayProperty* Property,
	const void* Value)
{
	FScriptArrayHelper ArrayHelper{Property, Value};
	const FProperty* InnerProperty = Property->Inner;
	TArray<TSharedPtr<FJsonValue>> Array;
	Array.Reserve(ArrayHelper.Num());
	for (int32 I = 0; I != ArrayHelper.Num(); ++I)
	{
		TSharedPtr<FJsonValue> InnerValue = ToPersistentJson(Context, InnerProperty, ArrayHelper.GetRawPtr(I));
		if (!InnerValue)
		{
			return nullptr;
		}
		Array.Add(::MoveTemp(InnerValue));
	}
	return MakeShared<FJsonValueArray>(::MoveTemp(Array));
}

AUTORTFM_DISABLE_IF(WITH_VERSE_VM) static TSharedPtr<FJsonValue> MapToPersistentJson(
	FPersistentContext Context,
	const FMapProperty* Property,
	const void* Value)
{
	FScriptMapHelper MapHelper{Property, Value};
	const FProperty* KeyProperty = Property->KeyProp;
	const FProperty* ValueProperty = Property->ValueProp;
	TArray<TSharedPtr<FJsonValue>> Array;
	Array.Reserve(MapHelper.Num());
	for (auto I = MapHelper.CreateIterator(); I; ++I)
	{
		TSharedPtr<FJsonValue> JsonKey = ToPersistentJson(Context, KeyProperty, MapHelper.GetKeyPtr(I));
		if (!JsonKey)
		{
			return nullptr;
		}
		TSharedPtr<FJsonValue> JsonValue = ToPersistentJson(Context, ValueProperty, MapHelper.GetValuePtr(I));
		if (!JsonValue)
		{
			return nullptr;
		}
		TSharedRef<FJsonObject> Entry = MakeShared<FJsonObject>();
		// Wrap in an object to match legacy representation.
		Entry->SetField(Persistence::KeyKey, Wrap(::MoveTemp(JsonKey)));
		Entry->SetField(Persistence::ValueKey, Wrap(::MoveTemp(JsonValue)));
		Array.Add(MakeShared<FJsonValueObject>(::MoveTemp(Entry)));
	}
	return MakeShared<FJsonValueArray>(::MoveTemp(Array));
}

TSharedPtr<FJsonValue> ToPersistentJson(
	FPersistentContext Context,
	const FProperty* Property,
	void* Value)
{
	FPersistentClassCacheScope ClassCacheScope;
	if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
	{
		return MakeShared<FJsonValueBoolean>(BoolProperty->GetPropertyValue(Value));
	}
	if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Property))
	{
		return MakeShared<FJsonValueNumber>(DoubleProperty->GetFloatingPointPropertyValue(Value));
	}
	if (const FIntProperty* IntProperty = CastField<FIntProperty>(Property))
	{
		return Int64ToJson(IntProperty->GetPropertyValue(Value));
	}
	if (const FInt64Property* Int64Property = CastField<FInt64Property>(Property))
	{
		return Int64ToJson(Int64Property->GetPropertyValue(Value));
	}
	if (const FVerseStringProperty* VerseStringProperty = CastField<FVerseStringProperty>(Property))
	{
		const ::Verse::FNativeString* VerseStringValue = VerseStringProperty->GetPropertyValuePtr(Value);
		if (VerseStringValue->IsEmpty())
		{
			return MakeShared<FJsonValueArray>(TArray<TSharedPtr<FJsonValue>>{});
		}
		return MakeShared<FJsonValueString>(VerseStringToFString(*VerseStringValue));
	}
	if (const FByteProperty* ByteProperty = CastField<FByteProperty>(Property))
	{
		return MakeShared<FJsonValueNumber>(ByteProperty->GetPropertyValue(Value));
	}
	if (const FOptionalProperty* OptionalProperty = CastField<FOptionalProperty>(Property))
	{
		if (!OptionalProperty->IsSet(Value))
		{
			return MakeShared<FJsonValueBoolean>(false);
		}
		TSharedPtr<FJsonValue> OptionalValue = ToPersistentJson(
			Context,
			OptionalProperty->GetValueProperty(),
			OptionalProperty->GetValuePointerForReplace(Value));
		if (!OptionalValue)
		{
			return nullptr;
		}
		return Wrap(OptionalValue);
	}
	if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
	{
		FString FullEnumName = GenerateFullEnumName(EnumProperty, Value);
		return MakeShared<FJsonValueString>(::MoveTemp(FullEnumName));
	}
	if (const FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
	{
		return ObjectToPersistentJson(Context, ObjectProperty, Value);
	}
	if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
	{
		return StructToPersistentJson(Context, StructProperty, Value);
	}
	if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
	{
		return ArrayToPersistentJson(Context, ArrayProperty, Value);
	}
	if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
	{
		return MapToPersistentJson(Context, MapProperty, Value);
	}
#if WITH_VERSE_VM
	if (const FVRestValueProperty* RestValueProperty = CastField<FVRestValueProperty>(Property))
	{
		return ToPersistentJson(Context, RestValueProperty->GetPropertyValuePtr(Value)->Get(Context));
	}
#endif
	return nullptr;
}

#if WITH_VERSE_VM
TSharedPtr<FJsonValue> ToPersistentJson(FPersistentContext Context, VValue Value)
{
	return AutoRTFM::Open([&]
	{
		return ToJSON(Context, Value, EValueJSONFormat::Persistence, [](FRunningContext Context, VValue Value, EValueJSONFormat, TMap<const void*, EVisitState>&, uint32, FJsonObject*) -> TSharedPtr<FJsonValue> {
			UObject* Object = Value.ExtractUObject();
			if (!Object)
			{
				return nullptr;
			}
			TSharedPtr<FJsonObject> JsonObject = ObjectToPersistentJson(Context, Object);
			if (!JsonObject)
			{
				return nullptr;
			}
			return MakeShared<FJsonValueObject>(JsonObject);
		});
	});
}
#endif

static bool FromPersistentJson(
	FPersistentContext Context,
	const FJsonObject& JsonObject,
	const UStruct* Struct,
	void* Value)
{
	auto JsonValues = MapFromPersistentJson(JsonObject);
	if (!JsonValues)
	{
		return false;
	}
	for (TFieldIterator<FProperty> I{Struct}; I; ++I)
	{
		FProperty* FieldProperty = *I;
		check(FieldProperty != nullptr);
		void* FieldValue = FieldProperty->ContainerPtrToValuePtr<void>(Value);
		if (IsSkippedField(FieldProperty))
		{
			continue;
		}
		TOptional<FString> ShortName = PropertyToShortName(FieldProperty);
		if (!ShortName)
		{
			return false;
		}
		const TSharedPtr<FJsonValue>* JsonValue = JsonValues->FindByHash(GetTypeHash(FStringView(*ShortName)), FStringView(*ShortName));
		if (!JsonValue)
		{
			// Fields may be added.  Use the CDO value.
			continue;
		}
		// Ignore the CDO value if a value is provided in `JsonValues`.
		FieldProperty->DestroyValue(FieldValue);
		FieldProperty->InitializeValue(FieldValue);
		if (!FromPersistentJson(Context, **JsonValue, FieldProperty, FieldValue))
		{
			return false;
		}
	}
	return true;
}

static UObject* ObjectFromPersistentJson(
	FPersistentContext Context,
	const FJsonObject& JsonObject,
	const UClass* DeclaredClass)
{
	const UClass* Class = ResolvePersistentObjectClass(JsonObject, *DeclaredClass);
	if (!Class)
	{
		return nullptr;
	}
	if (!Class->ClassWithin)
	{
		return nullptr;
	}
	if (!Class->ClassConstructor)
	{
		return nullptr;
	}
	ISolarisModule& SolarisModule = ISolarisModule::Get();
	TSharedRef<ISolarisRuntime> SolarisRuntime = SolarisModule.GetRuntime();
	FStaticConstructObjectParameters Parameters(Class);
	FInstantiationContext InstantiationContext = FInstantiationScope::Get();
	if (Verse::bPersistableObjectTransientPackageOuter)
	{
		InstantiationContext.Outer = GetTransientPackage();
	}
	if (!Verse::bPersistableObjectCallInitInstanceFunctions)
	{
		InstantiationContext.bCallInitInstanceFunctions = false;
	}
	FInstantiationScope InstantiationScope{InstantiationContext};
	Parameters.Outer = InstantiationContext.Outer;
	Parameters.SetFlags = InstantiationContext.Flags;
	UObject* Object = StaticConstructObject_Internal(Parameters);
	if (!FromPersistentJson(Context, JsonObject, Class, Object))
	{
		return nullptr;
	}
	return Object;
}

UObject* ObjectFromPersistentJson(
	FPersistentContext Context,
	const FJsonValue& JsonValue,
	const UClass* Class)
{
	FPersistentClassCacheScope ClassCacheScope;
	const TSharedPtr<FJsonObject>* JsonObject;
	if (!JsonValue.TryGetObject(JsonObject))
	{
		return nullptr;
	}
	return ObjectFromPersistentJson(Context, **JsonObject, Class);
}

static bool ObjectFromPersistentJson(
	FPersistentContext Context,
	const FJsonValue& JsonValue,
	const FObjectProperty* Property,
	void* Value)
{
	const TSharedPtr<FJsonObject>* JsonObject;
	if (!JsonValue.TryGetObject(JsonObject))
	{
		return false;
	}
	UClass* Class = Property->PropertyClass;
	if (!Class)
	{
		return false;
	}
	UObject* Object = ObjectFromPersistentJson(Context, **JsonObject, Class);
	if (!Object)
	{
		return false;
	}
	Property->SetObjectPropertyValue(Value, Object);
	return true;
}

static bool StructFromPersistentJson(
	FPersistentContext Context,
	const FJsonValue& JsonValue,
	const FStructProperty* Property,
	void* Value)
{
	const TSharedPtr<FJsonObject>* JsonObject;
	if (JsonValue.TryGetObject(JsonObject))
	{
		UStruct* Struct = Property->Struct;
		if (!Struct)
		{
			return false;
		}
		if (IsVerseVector3(Struct))
		{
			if (TSharedPtr<FJsonObject> Migrated = MigrateVector3AsPositionJson(**JsonObject))
			{
				return FromPersistentJson(Context, *Migrated, Struct, Value);
			}
		}
		if (!FromPersistentJson(Context, **JsonObject, Struct, Value))
		{
			return false;
		}
		return true;
	}
	if (IsTupleStruct(Property->Struct))
	{
		FUtf8String String;
		if (JsonValue.TryGetUtf8String(String))
		{
			auto I = String.begin();
			for (TFieldIterator<FProperty> J{Property->Struct}; J; ++J)
			{
				FProperty* FieldProperty = *J;
				check(FieldProperty != nullptr);
				if (IsStructPaddingDummy(FieldProperty))
				{
					continue;
				}
				FByteProperty* FieldByteProperty = CastField<FByteProperty>(FieldProperty);
				if (!FieldByteProperty)
				{
					return false;
				}
				if (I == String.end())
				{
					// The string is shorter than the tuple's field count.
					return false;
				}
				void* FieldValue = FieldByteProperty->ContainerPtrToValuePtr<void>(Value);
				FieldByteProperty->SetPropertyValue(FieldValue, *I);
				++I;
			}
			return true;
		}
		const TArray<TSharedPtr<FJsonValue>>* JsonArray;
		if (JsonValue.TryGetArray(JsonArray))
		{
			auto I = JsonArray->begin();
			for (TFieldIterator<FProperty> J{Property->Struct}; J; ++J)
			{
				FProperty* FieldProperty = *J;
				check(FieldProperty != nullptr);
				if (IsStructPaddingDummy(FieldProperty))
				{
					continue;
				}
				if (I == JsonArray->end())
				{
					// The array is shorter than the tuple's field count.
					return false;
				}
				void* FieldValue = FieldProperty->ContainerPtrToValuePtr<void>(Value);
				if (!FromPersistentJson(Context, **I, FieldProperty, FieldValue))
				{
					return false;
				}
				++I;
			}
			return true;
		}
	}
	return false;
}

static bool ArrayFromPersistentJson(
	FPersistentContext Context,
	const FJsonObject& JsonObject,
	const FArrayProperty* Property,
	void* Value)
{
	auto&& JsonValues = JsonObject.Values;
	auto NumElements = JsonValues.Num();
	FScriptArrayHelper ArrayHelper{Property, Value};
	const FProperty* InnerProperty = Property->Inner;
	for (auto&& [FieldKey, FieldJsonValue] : JsonValues)
	{
		{
			// A dummy padding field implies an empty tuple.
			int32 Index;
			if (FStringView(FieldKey).FindChar('$', Index))
			{
				if (NumElements != 1)
				{
					// The padding marker should be the only field in the object.
					return false;
				}
				return true;
			}
		}
		{
			int32 Index = ArrayHelper.AddValue();
			if (!FromPersistentJson(Context, *FieldJsonValue, InnerProperty, ArrayHelper.GetRawPtr(Index)))
			{
				return false;
			}
		}
	}
	return true;
}

static bool ArrayFromPersistentJson(
	FPersistentContext Context,
	const TArray<TSharedPtr<FJsonValue>>& JsonArray,
	const FArrayProperty* Property,
	void* Value)
{
	FScriptArrayHelper ArrayHelper{Property, Value};
	const FProperty* InnerProperty = Property->Inner;
	for (const TSharedPtr<FJsonValue>& ElementJsonValue : JsonArray)
	{
		int32 Index = ArrayHelper.AddValue();
		if (!FromPersistentJson(Context, *ElementJsonValue, InnerProperty, ArrayHelper.GetRawPtr(Index)))
		{
			return false;
		}
	}
	return true;
}

static bool ArrayFromPersistentJson(
	FPersistentContext Context,
	const FJsonValue& JsonValue,
	const FArrayProperty* Property,
	void* Value)
{
	const TSharedPtr<FJsonObject>* JsonObject;
	if (JsonValue.TryGetObject(JsonObject))
	{
		return ArrayFromPersistentJson(Context, **JsonObject, Property, Value);
	}
	const TArray<TSharedPtr<FJsonValue>>* JsonArray;
	if (JsonValue.TryGetArray(JsonArray))
	{
		return ArrayFromPersistentJson(Context, *JsonArray, Property, Value);
	}
	return false;
}

static bool MapFromJson(
	FPersistentContext Context,
	const FJsonValue& JsonValue,
	const FMapProperty* Property,
	void* Value)
{
	const TArray<TSharedPtr<FJsonValue>>* Array;
	if (!JsonValue.TryGetArray(Array))
	{
		return false;
	}
	FScriptMapHelper MapHelper{Property, Value};
	const FProperty* KeyProperty = Property->KeyProp;
	const FProperty* ValueProperty = Property->ValueProp;
	for (const TSharedPtr<FJsonValue>& Element : *Array)
	{
		const TSharedPtr<FJsonObject>* JsonObject;
		if (!Element->TryGetObject(JsonObject))
		{
			return false;
		}
		TSharedPtr<FJsonValue> KeyValue = (*JsonObject)->TryGetField(Persistence::KeyKey);
		if (!KeyValue)
		{
			return false;
		}
		// Unwrap from object to match legacy representation.
		KeyValue = Unwrap(*KeyValue);
		if (!KeyValue)
		{
			return false;
		}
		TSharedPtr<FJsonValue> ValueValue = (*JsonObject)->TryGetField(Persistence::ValueKey);
		if (!ValueValue)
		{
			return false;
		}
		// Unwrap from object to match legacy representation.
		ValueValue = Unwrap(*ValueValue);
		if (!ValueValue)
		{
			return false;
		}
		int32 Index = MapHelper.AddDefaultValue_Invalid_NeedsRehash();
		if (!FromPersistentJson(Context, *KeyValue, KeyProperty, MapHelper.GetKeyPtr(Index)))
		{
			return false;
		}
		if (!FromPersistentJson(Context, *ValueValue, ValueProperty, MapHelper.GetValuePtr(Index)))
		{
			return false;
		}
	}
	MapHelper.Rehash();
	return true;
}

bool FromPersistentJson(
	FPersistentContext Context,
	const FJsonValue& JsonValue,
	const FProperty* Property,
	void* Value)
{
	FPersistentClassCacheScope ClassCacheScope;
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
	if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Property))
	{
		double DoubleValue;
		if (!JsonValue.TryGetNumber(DoubleValue))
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
	if (const FInt64Property* Int64Property = CastField<FInt64Property>(Property))
	{
		int64 Int64Value;
		if (!TryGetInt64(JsonValue, Int64Value))
		{
			return false;
		}
		Int64Property->SetPropertyValue(Value, Int64Value);
		return true;
	}
	if (const FVerseStringProperty* VerseStringProperty = CastField<FVerseStringProperty>(Property))
	{
		FUtf8String StringValue;
		if (!TryGetUtf8String(JsonValue, StringValue))
		{
			return false;
		}
		VerseStringProperty->SetPropertyValue(Value, FUtf8StringViewToVerseString(StringValue));
		return true;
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
		bool BoolValue;
		if (JsonValue.TryGetBool(BoolValue))
		{
			if (BoolValue)
			{
				return false;
			}
			OptionalProperty->MarkUnset(Value);
			return true;
		}
		TSharedPtr<FJsonValue> ElementValue = Unwrap(JsonValue);
		if (!ElementValue)
		{
			return false;
		}
		void* OptionalValue = OptionalProperty->MarkSetAndGetInitializedValuePointerToReplace(Value);
		if (!FromPersistentJson(Context, *ElementValue, OptionalProperty->GetValueProperty(), OptionalValue))
		{
			return false;
		}
		return true;
	}
	if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Property))
	{
		UEnum* Enum = EnumProperty->GetEnum();
		// `void` is represented as `EVerseTrue`, which has a single value, so whatever was stored is accepted:
		// this VM writes "EVerseTrue::Value" and the VerseVM writes the value that was converted to void (e.g. `false` or `0`).
		if (Enum == StaticEnum<EVerseTrue>() && CVarPersistenceAcceptAnyVoidValue.GetValueOnAnyThread())
		{
			EnumProperty->GetUnderlyingProperty()->SetIntPropertyValue(Value, static_cast<int64>(EVerseTrue::Value));
			return true;
		}
		FString FullEnumName;
		if (!JsonValue.TryGetString(FullEnumName))
		{
			return false;
		}
		int64 EnumValue = Enum->GetValueByName(*FullEnumName);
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
		return ObjectFromPersistentJson(Context, JsonValue, ObjectProperty, Value);
	}
	if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
	{
		return StructFromPersistentJson(Context, JsonValue, StructProperty, Value);
	}
	if (const FArrayProperty* ArrayProperty = CastField<FArrayProperty>(Property))
	{
		return ArrayFromPersistentJson(Context, JsonValue, ArrayProperty, Value);
	}
	if (const FMapProperty* MapProperty = CastField<FMapProperty>(Property))
	{
		return MapFromJson(Context, JsonValue, MapProperty, Value);
	}
	return false;
}
}
