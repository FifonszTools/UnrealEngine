// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/StringFwd.h"
#include "HAL/Platform.h"

class FArchive;
class FName;
class UScriptStruct;

namespace Chaos::VisualDebugger
{
	/**
	 * Writes the reflected fields of Data, an instance of Struct, so CVD can show them later.
	 *
	 * No type's own serializer runs. Numbers, bools, enums, names, strings, arrays, sets, maps, optionals and
	 * instanced structs are copied field by field. Object references, weak ones and interfaces are recorded by
	 * name: the class, the outer and the object. Other fields, such as soft references, delegates and text, are
	 * not recorded.
	 *
	 * The bytes start with a hash of the struct's fields, so ReadStruct can tell when the struct changed since the recording
	 * was made. While CVD records, the fields are also described in the trace, once per struct.
	 */
	CHAOS_API void WriteStruct(FArchive& Ar, const UScriptStruct& Struct, const void* Data);

	/**
	 * Reads what WriteStruct wrote back into Data, which must be an initialized instance of Struct.
	 *
	 * Bytes written for another version of Struct are read field by field: fields are matched by name, numbers are converted,
	 * removed fields are skipped and added fields keep their value. That needs the description of the recorded struct, which
	 * recordings carry, see LoadTracedStructDescription.
	 *
	 * Returns false, and sets the archive's error, when the bytes are short or malformed, or when they were written for another
	 * version of the struct that the recording doesn't describe. Data keeps whatever was read before the failure.
	 */
	CHAOS_API bool ReadStruct(FArchive& Ar, const UScriptStruct& Struct, void* Data);

	/** Moves past what WriteStruct wrote, for a struct that isn't read. False, with the archive's error set, if the recording doesn't describe it. */
	CHAOS_API bool SkipStruct(FArchive& Ar);

	/** The path a recording uses to name Struct. Cached, so it's cheap to call for every traced entry. */
	CHAOS_API FName GetTracedStructPath(const UScriptStruct& Struct);

	/**
	 * Finds the struct to read what WriteStruct wrote for TypePath into, given an archive about to read it. That's the struct
	 * itself if CVD is allowed to create it. Allowed structs are:
	 * - structs passed to a typed FChaosVDExtraDataCategory::AddEntry call, and their children.
	 * - structs without C++ code, such as user-defined structs.
	 *
	 * Anything else would run C++ code chosen by the recording. For those, and for structs that aren't loaded, it's a property bag
	 * with the fields the recording describes, where nested structs CVD has show as themselves when their fields match. Null if the
	 * recording doesn't describe them. A struct whose recorded fields include object references shows as a bag of its own fields,
	 * where each reference is text. An allowed struct that changed since the recording shows as a bag of the recorded fields, so
	 * fields it no longer has still show. No struct is ever read through its own serializer. Bags are only created on the game thread.
	 */
	CHAOS_API const UScriptStruct* FindRecordedStructType(FName TypePath, FArchive& Ar);

	/** Whether Struct is a property bag FindRecordedStructType built from a recording. */
	CHAOS_API bool IsRecordedStructBag(const UScriptStruct& Struct);

	/** The type name of the trace data that describes traced structs. */
	CHAOS_API extern const FStringView TracedStructDescriptionTypeName;

	/** Writes the description of Struct that LoadTracedStructDescription loads. Recordings do it the first time they write a struct. */
	CHAOS_API void WriteTracedStructDescription(FArchive& Ar, const UScriptStruct& Struct);

	/** Loads the description of a traced struct, written when a recording first used it. False, with the archive's error set, if it's malformed. */
	CHAOS_API bool LoadTracedStructDescription(FArchive& Ar);

	/** Starts a new recording session, in which every struct is described again the first time it's written. */
	void ResetTracedStructDescriptions();

	/** Allows CVD to create GetStruct()'s struct and its children when reading a recording. */
	struct FChaosVDTracedStructRegistration
	{
		CHAOS_API explicit FChaosVDTracedStructRegistration(UScriptStruct* (*InGetStruct)());
		CHAOS_API ~FChaosVDTracedStructRegistration();

		FChaosVDTracedStructRegistration(const FChaosVDTracedStructRegistration&) = delete;
		FChaosVDTracedStructRegistration& operator=(const FChaosVDTracedStructRegistration&) = delete;

		UScriptStruct* (*GetStruct)();
	};

	/**
	 * Registers StructType as soon as the module that uses this template is loaded, so a recording can be opened
	 * in an editor that never ran the code that traced it.
	 */
	template<typename StructType>
	struct TChaosVDTracedStructRegistration
	{
		static inline const FChaosVDTracedStructRegistration Instance{ &StructType::StaticStruct };
	};
}
