// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Containers/UnrealString.h"

class FFieldClass;
class FProperty;

namespace Verse
{
	class FNativeString;
}

/**
 * How a value crosses between the Verse layout and the UE layout of a reflected property. Verse has a single `int`
 * (int64), a single `float` (double), its own `string`, and stores an enum value in a byte; so int32, int8, uint8,
 * float, FString and enums with an int32 or int64 storage are converted in and out, and a container of such
 * elements, an option over an object, or a set (a Verse map of its elements to the empty tuple) is copied element by
 * element. Everything else has the same layout on both sides, the storage types among them (VerseScriptReflection.cpp):
 * an FName is a `name`, an FText a `text`, a soft pointer a `soft_object_reference`, each a Verse struct laid out as the
 * value, so an element of one is copied, not converted, when its container is. So is a nullable object reference, which
 * Verse sees as `?t`: the Verse option of an object is one pointer, null when unset, the engine's own layout for `T*`.
 *
 * One table, indexed by the UE property class, gives each row's kind and each way's conversion in C++ (ConvertValue
 * applies them, a container's to its elements). A backend lowers a crossing from the row: the Blueprint VM backend wraps
 * it in the USolarisUtilLibrary::Convert* UFunction of the row's kind.
 */
namespace Verse::BPVerseInterop
{
	/** The row of the conversion table, so that a backend can attach its own lowering to each. */
	enum class ETypeConversionKind : uint8
	{
		String,
		Int32,
		Int8,
		Byte,
		Float,
		EnumInt32,
		EnumInt64,
		// Copied element by element; no scalar conversion.
		Array,
		Map,
		Optional,
		Set,
		Interface,
	};

	struct FTypeConversion
	{
		using FConvertFunc = void (*)(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress);

		FFieldClass* Class;
		bool (*Applies)(const FProperty*); // null: every property of the class
		ETypeConversionKind Kind;
		FConvertFunc ToVerse;
		FConvertFunc FromVerse;

		/**
		 * Whether the row has no scalar conversion: a container, whose elements convert, or an interface, which the
		 * Blueprint VM backend converts with the VM's own casts (FCodeGenerator::EmitConvertUEToVerse).
		 */
		bool IsContainer() const { return Kind >= ETypeConversionKind::Array; }
	};

	/** The row for the UE property's exact class, or null when it has the same layout on both sides. */
	BPVERSEINTEROP_API const FTypeConversion* FindTypeConversion(const FProperty* Property);

	/**
	 * Copies a value between the UE layout and the Verse layout of one property type. One of the two properties is the
	 * UE one; the Verse layout of every converted type has no row, so the direction is read from whichever side has one.
	 */
	BPVERSEINTEROP_API void ConvertValue(const FProperty* Destination, void* DestinationAddress, const FProperty* Source, const void* SourceAddress);

	/** The scalar conversions of the table's rows, for a backend's own wrappers of them. */
	namespace Conversions
	{
		BPVERSEINTEROP_API FString VerseStringToFString(const ::Verse::FNativeString& VerseString);
		BPVERSEINTEROP_API ::Verse::FNativeString FStringToVerseString(const FString& String);
		inline int64 I32ToI64(int32 Value) { return Value; }
		inline int64 ByteToI64(uint8 Value) { return Value; }
		inline int64 I8ToI64(int8 Value) { return Value; }
		inline int32 ByteToI32(uint8 Value) { return Value; }
		inline double F32ToF64(float Value) { return Value; }
		// Narrowing is unchecked: the Verse-side parameter types are range refinements, so the value is already in range.
		inline uint8 I64ToByte(int64 Value) { return static_cast<uint8>(Value); }
		inline int8 I64ToI8(int64 Value) { return static_cast<int8>(Value); }
		inline int32 I64ToI32(int64 Value) { return static_cast<int32>(Value); }
		inline uint8 I32ToByte(int32 Value) { return static_cast<uint8>(Value); }
		inline float F64ToF32(double Value) { return static_cast<float>(Value); }
	}
}
