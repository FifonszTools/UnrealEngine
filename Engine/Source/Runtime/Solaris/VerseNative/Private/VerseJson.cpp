// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseJson.h"

#include "AutoRTFM.h"
#include "CoreMinimal.h"
#include "JsonObjectConverter.h"
#include "VerseString.h"
#include "VerseVM/Inline/VVMValueInline.h"
#include "VerseVM/VBPVMDynamicProperty.h"
#include "VerseVM/VVMClass.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMJson.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMObject.h"
#include "VerseVM/VVMValue.h"
#include "VerseVM/VVMValuePrinting.h"
#include "UObject/Class.h"
#include "UObject/StrProperty.h"
#include "UObject/VerseValueProperty.h"
#include "UObject/PropertyOptional.h"
#include "Policies/CondensedJsonPrintPolicy.h"

namespace UE::Verse
{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
// Remove this once deduced `this` is supported.
template <typename ArgType>
AUTORTFM_DISABLE decltype(auto) DeducedThisHack(ArgType&& Arg)
{
	return [Arg = ::Forward<decltype(Arg)>(Arg)](
		::Verse::FRunningContext Context,
		::Verse::VValue Value,
		::Verse::EValueJSONFormat Format,
		TMap<const void*, ::Verse::EVisitState>& VisitedObjects,
		uint32 RecursionDepth,
		FJsonObject* Defs) -> TSharedPtr<FJsonValue> {
		return Arg(Arg, Context, Value, Format, VisitedObjects, RecursionDepth, Defs);
	};
}
#endif

AUTORTFM_DISABLE static TSharedPtr<FJsonObject> ObjectToJson(const UObject* ForObject, TMap<const void*, ::Verse::EVisitState>& VisitedObjects, const uint32 RecursionDepth, ::Verse::FRunningContext* Context)
{
	if (ForObject)
	{
		constexpr int64 CheckFlags = 0;
		constexpr int64 SkipFlags = 0;

		FJsonObjectConverter::CustomExportCallback ExportCallback;
		auto UObjectToJson = [&](const UObject* Object) -> TSharedPtr<FJsonObject>
			{
				VisitedObjects.Add(Object, ::Verse::EVisitState::Visiting);
				TSharedRef<FJsonObject> JsonObject = MakeShared<FJsonObject>();
				if (!FJsonObjectConverter::UStructToJsonObject(Object->GetClass(), Object, JsonObject, CheckFlags, SkipFlags, &ExportCallback, EJsonObjectConversionFlags::SkipStandardizeCase))
				{
					UE_LOGF(LogJson, Error, "ObjectToJson - Failed to convert '%ls' to JSON.", *Object->GetPathName());
					return nullptr;
				}
				JsonObject->SetStringField(TEXT("Ref"), FString::Printf(TEXT("@0x%p"), Object));
				VisitedObjects.Add(Object, ::Verse::EVisitState::Visited);
				return JsonObject;
			};

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
		// VValue callback
		// - print recursive objects using Ref/<pointer>
		// - fallback to `AppendToString` for unsupported `ToJSON` VCells
		auto Callback = [&] AUTORTFM_DISABLE (auto&& Callback, ::Verse::FRunningContext Context, ::Verse::VValue Value, ::Verse::EValueJSONFormat Format, TMap<const void*, ::Verse::EVisitState>& VisitedObjects, uint32 RecursionDepth, FJsonObject* Defs) -> TSharedPtr<FJsonValue> {
			if (Value.IsCellOfType<::Verse::VClass>() || Value.IsCellOfType<::Verse::VObject>())
			{
				::Verse::VCell* Cell = Value.ExtractCell();
				if (VisitedObjects.Contains(Cell))
				{
					return MakeShared<FJsonValueString>(FString::Printf(TEXT("Ref/@0x%p"), Cell));
				}
				TMap<const void*, ::Verse::EVisitState> Temp;
				TSharedPtr<FJsonValue> Result = Value.AsCell().ToJSON(Context, Format, VisitedObjects, DeducedThisHack(Callback), RecursionDepth, Defs);
				const TSharedPtr<FJsonObject>* JsonObject;
				if (!Result || !Result->TryGetObject(JsonObject))
				{
					return nullptr;
				}
				(*JsonObject)->SetStringField(TEXT("Ref"), FString::Printf(TEXT("@0x%p"), Cell));
				return Result;
			}
			if (Value.IsUObject())
			{
				UObject* UEObject = Value.AsUObject();
				if (VisitedObjects.Contains(UEObject))
				{
					return MakeShared<FJsonValueString>(FString::Printf(TEXT("Ref/@0x%p"), UEObject));
				}
				TSharedPtr<FJsonObject> Object = ObjectToJson(UEObject, VisitedObjects, RecursionDepth, &Context);
				return MakeShared<FJsonValueObject>(Object);
			}
			if (Value.IsCell())
			{
				TSharedPtr<FJsonValue> Result = Value.AsCell().ToJSON(Context, Format, VisitedObjects, DeducedThisHack(Callback), RecursionDepth, Defs);
				if (!Result)
				{
					// fallback to `AppendToString` as we want as much info as possible
					TUtf8StringBuilder<64> Builder;
					TSet<const void*> Keys;
					VisitedObjects.GetKeys(Keys);
					Value.AppendToString(Context, Builder, ::Verse::EValueStringFormat::VerseSyntax, Keys, RecursionDepth);
					Result = MakeShared<FJsonValueString>(FString(Builder));
				}
				return Result;
			}
			return nullptr;
		};
#endif

		// FProperty callback
		ExportCallback = FJsonObjectConverter::CustomExportCallback::CreateLambda([&](FProperty* Property, const void* Value) -> TSharedPtr<FJsonValue> {
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
			// Custom export logic for Verse VM properties.
			if (IsVerseProperty(Property))
			{
				// Verse VM handles its own conversion to JSON format.
				// TODO: Change the analytics .native.verse to directly pass a FNativeType...
				//		 Then we can directly export VerseVM values without using the native representation.
				return VersePropertyToJSON(
					Context ? *Context : ::Verse::FRunningContextPromise{},
					Property,
					Value,
					VisitedObjects,
					DeducedThisHack(Callback),
					RecursionDepth);
			}
#endif
			// print class names instead of using the default FObjectProperty behavior
			if (FClassProperty* ClassProperty = CastField<FClassProperty>(Property))
			{
				return MakeShared<FJsonValueString>(ClassProperty->GetAuthoredName());
			}

			// We need this to force objects to printed by value
			if (FObjectProperty* ObjectProperty = CastField<FObjectProperty>(Property))
			{
				UObject* Object = ObjectProperty->GetObjectPropertyValue(Value);
				// `nullptr` or `UStruct` are only possible for type values.  Treat as such.
				if (!Object || Object->IsA<UStruct>())
				{
					return MakeShared<FJsonValueString>(ObjectProperty->GetAuthoredName());
				}

				if (VisitedObjects.Contains(Object))
				{
					return MakeShared<FJsonValueString>(FString::Printf(TEXT("Ref/@0x%p"), Object));
				}

				if (TSharedPtr<FJsonObject> JsonObject = UObjectToJson(Object))
				{
					TSharedRef<FJsonValueObject> Result = MakeShared<FJsonValueObject>(JsonObject);
					Result->Type = EJson::Object;
					return Result;
				}
			}

#if WITH_VERSE_BPVM
			if (FVerseDynamicProperty* DynamicProperty = CastField<FVerseDynamicProperty>(Property))
			{
				// handling for FVerseDynamicProperty is complex, for now we just output the fact that it's a dynamic prop
				return MakeShared<FJsonValueString>("\"DYNAMIC_PROPERTY\"");
			}
#endif
			return nullptr;
		});

		return UObjectToJson(ForObject);
	}
	return nullptr;
}

TSharedPtr<FJsonObject> ObjectToJson(const UObject* ForObject, ::Verse::FRunningContext* Context)
{
	return AutoRTFM::Open([&]
	{
		TMap<const void*, ::Verse::EVisitState> VisitedObjects;
		return ObjectToJson(ForObject, VisitedObjects, /*RecursionDepth*/ 0, Context);
	});
}

bool ObjectToJson(const UObject* ForObject, FString& OutJsonString)
{
	TSharedPtr<FJsonObject> JsonObject = ObjectToJson(ForObject);
	if (!JsonObject.IsValid())
	{
		return false;
	}

	// Serialize the JsonObject into the output stream.
	TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> JsonWriter = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&OutJsonString);
	if (!FJsonSerializer::Serialize(JsonObject.ToSharedRef(), JsonWriter))
	{
		UE_LOGF(LogJson, Error, "ObjectToJson - Failed to serialize '%ls' to JSON.", *ForObject->GetPathName());
		return false;
	}

	return true;
}

} // namespace UE::Verse
