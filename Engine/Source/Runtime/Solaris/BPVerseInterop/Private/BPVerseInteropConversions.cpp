// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BPVerseInteropConversions.h"

#include "Containers/Array.h"
#include "UObject/EnumProperty.h"
#include "UObject/PropertyOptional.h"
#include "UObject/ScriptInterface.h"
#include "UObject/StrProperty.h"
#include "UObject/UnrealType.h"
#include "VerseString.h"
#include <type_traits>

namespace Verse::BPVerseInterop
{

FString Conversions::VerseStringToFString(const ::Verse::FNativeString& VerseString)
{
	return ::VerseStringToFString(VerseString);
}

::Verse::FNativeString Conversions::FStringToVerseString(const FString& String)
{
	return ::FStringToVerseString(String);
}

namespace
{
	// A scalar conversion as a row's conversion. The row already fixes the two types, so the properties go unused; the
	// second overload deduces them from the function pointer.
	template <typename ResultType, typename ArgumentType>
	void Apply(ResultType (*Function)(ArgumentType), void* Destination, const void* Source)
	{
		*static_cast<ResultType*>(Destination) = Function(*static_cast<const std::decay_t<ArgumentType>*>(Source));
	}
	template <auto Function>
	void Apply(const FProperty*, void* Destination, const FProperty*, const void* Source)
	{
		Apply(Function, Destination, Source);
	}

	// A container's elements convert one by one, each through ConvertValue.
	void ConvertArray(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress);
	void ConvertMap(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress);
	void ConvertOptional(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress);
	void ConvertSet(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress);
	// A TScriptInterface is the object and its interface pointer; the Verse side is the object alone.
	void ConvertInterfaceToObject(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress);
	void ConvertObjectToInterface(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress);

	struct FTypeRefinements
	{
		// A byte that carries an enum (TEnumAsByte) is an enum value, stored the way Verse stores one: no conversion.
		static bool IsPlainByte(const FProperty* Property)
		{
			return CastFieldChecked<FByteProperty>(Property)->Enum == nullptr;
		}

		static bool EnumHasInt32Storage(const FProperty* Property)
		{
			return CastFieldChecked<FEnumProperty>(Property)->GetUnderlyingProperty()->IsA<FIntProperty>();
		}

		static bool EnumHasInt64Storage(const FProperty* Property)
		{
			return CastFieldChecked<FEnumProperty>(Property)->GetUnderlyingProperty()->IsA<FInt64Property>();
		}

		static bool CanRepresentArray(const FProperty* Property)
		{
			return FindTypeConversion(CastFieldChecked<FArrayProperty>(Property)->Inner) != nullptr;
		}

		static bool CanRepresentMap(const FProperty* Property)
		{
			const FMapProperty* MapProperty = CastFieldChecked<FMapProperty>(Property);
			return FindTypeConversion(MapProperty->KeyProp) != nullptr || FindTypeConversion(MapProperty->ValueProp) != nullptr;
		}

		// An option over an object converts even though the object does not: Verse's object property is non-nullable, so
		// its option uses the intrusive unset state (one pointer), while TOptional<TObjectPtr<T>> carries a flag. Soft, weak
		// and lazy references are FObjectPropertyBase too but have no intrusive state, so they lay out the same both ways.
		// A bare nullable object or interface, which Verse also sees as an option, is not an FOptionalProperty on the UE side
		// and has no row: its Verse option is the same pointer and crosses in place (ConvertValue unwraps it in a container).
		static bool CanRepresentOptional(const FProperty* Property)
		{
			const FProperty* Value = CastFieldChecked<FOptionalProperty>(Property)->GetValueProperty();
			return Value->IsA<FObjectProperty>() || FindTypeConversion(Value) != nullptr;
		}
	};

	class FTypeConversions
	{
	public:
		static const FTypeConversions& Get()
		{
			static const FTypeConversions Instance;
			return Instance;
		}

		const FTypeConversion* Find(const FProperty* Property) const
		{
			const FFieldClass* Class = Property->GetClass();
			for (const FTypeConversion& Entry : Entries)
			{
				if (Entry.Class == Class && (Entry.Applies == nullptr || Entry.Applies(Property)))
				{
					return &Entry;
				}
			}
			return nullptr;
		}

	private:
		FTypeConversions()
		{
			using namespace Conversions;
			using EKind = ETypeConversionKind;
			Entries =
			{
				// UE property class                refinement                                 kind               UE to Verse                         Verse to UE
				{ FStrProperty::StaticClass(),      nullptr,                                   EKind::String,     &Apply<&Conversions::FStringToVerseString>, &Apply<&Conversions::VerseStringToFString> },
				{ FIntProperty::StaticClass(),      nullptr,                                   EKind::Int32,      &Apply<&I32ToI64>,                  &Apply<&I64ToI32>             },
				{ FInt8Property::StaticClass(),     nullptr,                                   EKind::Int8,       &Apply<&I8ToI64>,                   &Apply<&I64ToI8>              },
				{ FByteProperty::StaticClass(),     FTypeRefinements::IsPlainByte,             EKind::Byte,       &Apply<&ByteToI64>,                 &Apply<&I64ToByte>            },
				{ FFloatProperty::StaticClass(),    nullptr,                                   EKind::Float,      &Apply<&F32ToF64>,                  &Apply<&F64ToF32>             },
				{ FEnumProperty::StaticClass(),     FTypeRefinements::EnumHasInt32Storage,     EKind::EnumInt32,  &Apply<&I32ToByte>,                 &Apply<&ByteToI32>            },
				{ FEnumProperty::StaticClass(),     FTypeRefinements::EnumHasInt64Storage,     EKind::EnumInt64,  &Apply<&I64ToByte>,                 &Apply<&ByteToI64>            },
				{ FArrayProperty::StaticClass(),    FTypeRefinements::CanRepresentArray,       EKind::Array,      &ConvertArray,                      &ConvertArray                 },
				{ FMapProperty::StaticClass(),      FTypeRefinements::CanRepresentMap,         EKind::Map,        &ConvertMap,                        &ConvertMap                   },
				{ FOptionalProperty::StaticClass(), FTypeRefinements::CanRepresentOptional,    EKind::Optional,   &ConvertOptional,                   &ConvertOptional              },
				{ FSetProperty::StaticClass(),      nullptr,                                   EKind::Set,        &ConvertSet,                        &ConvertSet                   },
				{ FInterfaceProperty::StaticClass(), nullptr,                                  EKind::Interface,  &ConvertInterfaceToObject,          &ConvertObjectToInterface     },
			};
		}

		TArray<FTypeConversion, TFixedAllocator<16>> Entries;
	};

	/**
	 * Whether Struct is the storage type of the value Value is (VerseScriptReflection.cpp, storage types): a native struct of
	 * one property, at offset zero and the struct's whole size, of the value's property class. `name` beside an FName, `text`
	 * beside an FText, a soft reference beside a soft pointer; the struct is laid out as the value, so its copy is the value's.
	 */
	bool IsStorageOf(const FStructProperty* Struct, const FProperty* Value)
	{
		const FProperty* Storage = Struct->Struct ? CastField<FProperty>(Struct->Struct->ChildProperties) : nullptr;
		return Storage && Storage->Next == nullptr && Storage->GetOffset_ForInternal() == 0 && Storage->GetSize() == Struct->GetSize()
			&& Storage->GetClass() == Value->GetClass() && Struct->Struct->GetCppStructOps() != nullptr;
	}

	/** The side of a crossing that is the storage type of the other side, if either is; null otherwise. */
	const FStructProperty* FindStorageStruct(const FProperty* Destination, const FProperty* Source)
	{
		if (const FStructProperty* Struct = CastField<FStructProperty>(Destination); Struct && IsStorageOf(Struct, Source))
		{
			return Struct;
		}
		if (const FStructProperty* Struct = CastField<FStructProperty>(Source); Struct && IsStorageOf(Struct, Destination))
		{
			return Struct;
		}
		return nullptr;
	}

	void ConvertInterfaceToObject(const FProperty*, void* DestinationAddress, const FProperty*, const void* SourceAddress)
	{
		*static_cast<UObject**>(DestinationAddress) = static_cast<const FScriptInterface*>(SourceAddress)->GetObject();
	}

	void ConvertObjectToInterface(const FProperty* Destination, void* DestinationAddress, const FProperty*, const void* SourceAddress)
	{
		// As execObjectToInterface: an object that does not implement the interface becomes a null interface.
		UClass* InterfaceClass = CastFieldChecked<FInterfaceProperty>(Destination)->InterfaceClass;
		UObject* Object = *static_cast<UObject* const*>(SourceAddress);
		FScriptInterface& Interface = *static_cast<FScriptInterface*>(DestinationAddress);
		if (Object && Object->GetClass()->ImplementsInterface(InterfaceClass))
		{
			Interface.SetObject(Object);
			Interface.SetInterface(Object->GetInterfaceAddress(InterfaceClass));
		}
		else
		{
			Interface.SetObject(nullptr);
		}
	}

	void ConvertArray(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress)
	{
		const FArrayProperty* DestinationArray = CastFieldChecked<FArrayProperty>(Destination);
		const FArrayProperty* SourceArray = CastFieldChecked<FArrayProperty>(Source);
		FScriptArrayHelper DestinationElements(DestinationArray, DestinationAddress);
		FScriptArrayHelper SourceElements(SourceArray, SourceAddress);
		DestinationElements.Resize(SourceElements.Num());
		for (int32 Index = 0; Index < SourceElements.Num(); ++Index)
		{
			ConvertValue(DestinationArray->Inner, DestinationElements.GetRawPtr(Index), SourceArray->Inner, SourceElements.GetRawPtr(Index));
		}
	}

	void ConvertMap(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress)
	{
		const FMapProperty* DestinationMap = CastFieldChecked<FMapProperty>(Destination);
		const FMapProperty* SourceMap = CastFieldChecked<FMapProperty>(Source);
		FScriptMapHelper DestinationPairs(DestinationMap, DestinationAddress);
		FScriptMapHelper SourcePairs(SourceMap, SourceAddress);
		DestinationPairs.EmptyValues(SourcePairs.Num());
		FDefaultConstructedPropertyElement Key(DestinationMap->KeyProp);
		FDefaultConstructedPropertyElement Value(DestinationMap->ValueProp);
		for (int32 Index = 0; Index < SourcePairs.GetMaxIndex(); ++Index)
		{
			if (SourcePairs.IsValidIndex(Index))
			{
				ConvertValue(DestinationMap->KeyProp, Key.GetObjAddress(), SourceMap->KeyProp, SourcePairs.GetKeyPtr(Index));
				ConvertValue(DestinationMap->ValueProp, Value.GetObjAddress(), SourceMap->ValueProp, SourcePairs.GetValuePtr(Index));
				DestinationPairs.AddPair(Key.GetObjAddress(), Value.GetObjAddress());
			}
		}
	}

	void ConvertOptional(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress)
	{
		// The option's unset state is intrusive on the Verse side of an object and a flag on the UE side, which is why the
		// two layouts of such an option differ at all; IsSet and MarkSet read and write either.
		const FOptionalProperty* DestinationOption = CastFieldChecked<FOptionalProperty>(Destination);
		const FOptionalProperty* SourceOption = CastFieldChecked<FOptionalProperty>(Source);
		if (SourceOption->IsSet(SourceAddress))
		{
			void* DestinationValue = DestinationOption->MarkSetAndGetInitializedValuePointerToReplace(DestinationAddress);
			ConvertValue(DestinationOption->GetValueProperty(), DestinationValue, SourceOption->GetValueProperty(), SourceOption->GetValuePointerForRead(SourceAddress));
		}
		else
		{
			DestinationOption->MarkUnset(DestinationAddress);
		}
	}

	void ConvertSet(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress)
	{
		// The Verse side of a set is a map of its elements to the empty tuple, whose value is never read.
		if (const FSetProperty* SourceSet = CastField<FSetProperty>(Source))
		{
			const FMapProperty* DestinationMap = CastFieldChecked<FMapProperty>(Destination);
			FScriptMapHelper DestinationPairs(DestinationMap, DestinationAddress);
			FScriptSetHelper SourceElements(SourceSet, SourceAddress);
			DestinationPairs.EmptyValues(SourceElements.Num());
			FDefaultConstructedPropertyElement Key(DestinationMap->KeyProp);
			FDefaultConstructedPropertyElement Value(DestinationMap->ValueProp);
			for (int32 Index = 0; Index < SourceElements.GetMaxIndex(); ++Index)
			{
				if (SourceElements.IsValidIndex(Index))
				{
					ConvertValue(DestinationMap->KeyProp, Key.GetObjAddress(), SourceSet->ElementProp, SourceElements.GetElementPtr(Index));
					DestinationPairs.AddPair(Key.GetObjAddress(), Value.GetObjAddress());
				}
			}
			return;
		}

		const FSetProperty* DestinationSet = CastFieldChecked<FSetProperty>(Destination);
		const FMapProperty* SourceMap = CastFieldChecked<FMapProperty>(Source);
		FScriptSetHelper DestinationElements(DestinationSet, DestinationAddress);
		FScriptMapHelper SourcePairs(SourceMap, SourceAddress);
		DestinationElements.EmptyElements(SourcePairs.Num());
		FDefaultConstructedPropertyElement Element(DestinationSet->ElementProp);
		for (int32 Index = 0; Index < SourcePairs.GetMaxIndex(); ++Index)
		{
			if (SourcePairs.IsValidIndex(Index))
			{
				ConvertValue(DestinationSet->ElementProp, Element.GetObjAddress(), SourceMap->KeyProp, SourcePairs.GetKeyPtr(Index));
				DestinationElements.AddElement(Element.GetObjAddress());
			}
		}
	}
}

const FTypeConversion* FindTypeConversion(const FProperty* Property)
{
	return FTypeConversions::Get().Find(Property);
}

void ConvertValue(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress)
{
	// A nullable UE object reference is a Verse option (VerseScriptReflection.cpp, IsNullableReference), and the Verse
	// option of an object is one pointer, null when unset: the object property under it is non-nullable, so the option
	// uses the intrusive unset state, which lives at the option's own address. Beside a UE object or interface, then, the
	// option is its value: the pointer is copied, or made from the interface, and a null lands as unset. Only when both
	// sides are options (TOptional<TObjectPtr<T>> beside `?t`) do the two layouts differ and ConvertOptional apply.
	auto UnwrapIntrusiveOption = [](const FProperty*& Property, const FProperty* Other)
	{
		const FOptionalProperty* Option = CastField<FOptionalProperty>(Property);
		if (Option && Option->GetValueProperty()->IsA<FObjectPropertyBase>() && Option->GetValueProperty()->HasIntrusiveUnsetOptionalState() && !Other->IsA<FOptionalProperty>())
		{
			Property = Option->GetValueProperty();
		}
	};
	UnwrapIntrusiveOption(Destination, Source);
	UnwrapIntrusiveOption(Source, Destination);

	// Find a conversion one way or the other
	FTypeConversion::FConvertFunc Conversion = nullptr;
	if (const FTypeConversion* Entry = FindTypeConversion(Source))
	{
		Conversion = Entry->ToVerse;
	}
	else if (const FTypeConversion* DestinationEntry = FindTypeConversion(Destination))
	{
		Conversion = DestinationEntry->FromVerse;
	}

	if (Conversion == nullptr)
	{
		// If they're the same type, just copy directly. This shouldn't really happen in practice
		if (Destination->SameType(Source))
		{
			Destination->CopyCompleteValue(DestinationAddress, SourceAddress);
		}
		else if (const FStructProperty* Storage = FindStorageStruct(Destination, Source))
		{
			Storage->CopyCompleteValue(DestinationAddress, SourceAddress);
		}
		else
		{
			// The Verse object property is non-nullable and may name the class through a different UClass object, so the
			// two sides are not the same type to FProperty; the value is one pointer either way.
			const FObjectPropertyBase* DestinationObject = CastField<FObjectPropertyBase>(Destination);
			const FObjectPropertyBase* SourceObject = CastField<FObjectPropertyBase>(Source);
			if (ensureMsgf(DestinationObject && SourceObject, TEXT("No conversion from %s to %s."), *Source->GetClass()->GetName(), *Destination->GetClass()->GetName()))
			{
				DestinationObject->SetObjectPropertyValue(DestinationAddress, SourceObject->GetObjectPropertyValue(SourceAddress));
			}
		}

		return;
	}

	Conversion(Destination, DestinationAddress, Source, SourceAddress);
}

} // namespace Verse::BPVerseInterop
