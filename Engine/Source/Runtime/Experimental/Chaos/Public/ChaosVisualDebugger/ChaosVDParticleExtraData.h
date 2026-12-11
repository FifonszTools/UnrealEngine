// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ChaosVisualDebugger/ChaosVDTracedStruct.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/StringFwd.h"
#include "HAL/Platform.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FArchive;
class UScriptStruct;

namespace Chaos::VisualDebugger
{
	class FChaosVDSerializableNameTable;

	/** A single traced struct: the path of its type and its fields, as written by WriteStruct. */
	struct FChaosVDExtraDataStructEntry
	{
		/** Full path of the UScriptStruct, e.g. "/Script/Mover.MoverDefaultSyncState".
		 *  Stored as FName so it deduplicates via the CVD name table when serialized
		 *  with FChaosVDMemoryWriter/Reader. NAME_None for an entry this version can't read. */
		FName StructTypePath;

		TArray<uint8> Bytes;

		CHAOS_API bool Serialize(FArchive& Ar);

		/** Writes Data, an instance of Struct, into this entry. */
		CHAOS_API void SerializeFrom(const UScriptStruct& Struct, const void* Data, const TSharedRef<FChaosVDSerializableNameTable>& NameTable);

		/** The struct to read this entry into, see FindRecordedStructType. */
		CHAOS_API const UScriptStruct* FindStructType() const;

		/** Reads this entry into Data, an initialized instance of the struct FindStructType returned. False if the bytes can't be read into it. */
		CHAOS_API bool ReadInto(const UScriptStruct& Struct, void* Data, const TSharedRef<FChaosVDSerializableNameTable>& NameTable) const;
	};

	/** A named group of struct entries.  Entries sharing a CategoryName are displayed together
	 *  in the CVD particle details panel under that category. */
	struct FChaosVDExtraDataCategory
	{
		FName CategoryName;
		/** Optional: ID of the CVD optional data channel this category was traced through.
		 *  NAME_None when the caller did not specify a channel. */
		FName SourceChannelId;
		TArray<FChaosVDExtraDataStructEntry> Entries;

		CHAOS_API bool Serialize(FArchive& Ar);

		/**
		 * Adds Data, an instance of Struct, as a new entry. Struct can be a child of T, which is how a collection of
		 * base pointers is traced. CVD only shows structs it was told about this way, or structs without C++ code,
		 * so use this typed version for native structs.
		 * This is a no-op when WITH_CHAOS_VISUAL_DEBUGGER is not set.
		 */
		template<typename T>
			requires requires { T::StaticStruct(); }
		void AddEntry(UScriptStruct* Struct, const T* Data)
		{
#if WITH_CHAOS_VISUAL_DEBUGGER
			(void)&TChaosVDTracedStructRegistration<T>::Instance;
			AddEntry(Struct, static_cast<const void*>(Data));
#endif
		}

		/** Adds Data, an instance of Struct, as a new entry. A native Struct only shows in CVD if it was also traced through the typed AddEntry. */
		CHAOS_API void AddEntry(UScriptStruct* Struct, const void* Data);
	};

	/**
	 * Per-particle extra data payload.  Contains an ordered list of named categories,
	 * each holding zero or more serialized struct entries.
	 *
	 * Written at runtime via TraceChaosVDParticleExtraData() and stored in
	 * FChaosVDParticleExtraDataContainer inside FChaosVDSolverFrameData::CustomData.
	 * On the editor side, FChaosVDParticleExtraDataComponent reads this container and
	 * injects the reconstructed structs into the particle details panel via the
	 * FChaosVDScene::OnParticleDetailsEnrichmentRequested delegate.
	 */
	struct FChaosVDParticleExtraData
	{
		CHAOS_API static FStringView WrapperTypeName;

		int32 SolverID = INDEX_NONE;
		int32 ParticleID = INDEX_NONE;

		TArray<FChaosVDExtraDataCategory> Categories;

		CHAOS_API bool Serialize(FArchive& Ar);

		bool HasValidData() const
		{
			return SolverID != INDEX_NONE && ParticleID != INDEX_NONE;
		}
	};

	/**
	 * Traces per-particle extra struct data for the current solver frame.
	 *
	 * Call this from any module (after the particle has been processed) to associate
	 * arbitrary named categories of UStructs with a specific particle. The data is
	 * keyed by SolverID + ParticleID and made available in the CVD particle details
	 * panel without requiring changes to the particle trace call site.
	 *
	 * This is a no-op when CVD tracing is disabled (WITH_CHAOS_VISUAL_DEBUGGER=0).
	 *
	 * @param SolverID       ID of the solver owning the particle.
	 * @param ParticleID     Index of the particle within the solver.
	 * @param InExtraData    Populated extra data payload to trace.
	 */
	CHAOS_API void TraceChaosVDParticleExtraData(int32 SolverID, int32 ParticleID, FChaosVDParticleExtraData& InExtraData);
}
