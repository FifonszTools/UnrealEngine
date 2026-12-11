// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

class FJsonObject;
class UStruct;
struct FChaosVDCollisionFilterDataV2;
struct FChaosVDParticleDataWrapper;
struct FChaosVDRecording;

namespace Chaos::VisualDebugger
{
	class FChaosVDSerializableNameTable;
	struct FChaosVDExtraDataStructEntry;
}

/**
 * Walks a recording frame by frame and exposes each kind of traced data as a JSON source.
 *
 * Sources:
 *   Frame                              Frame facts: solver, internal and server frame, tick offset, resim, keyframe, times.
 *   Particle                           World-space pose and velocities (AngVel in deg/s), object state, and the raw
 *                                      solver-space FChaosVDParticleDataWrapper under Raw.
 *   ExtraData.<Category>.<Struct>      Particle extra data, decoded the way the CVD details panel does it.
 *   GroundConstraint                   The character ground constraint of the particle: State, Settings, Data.
 *   Custom.<TypeName>                  Any other custom frame data container, reflected whole. Frame scope only.
 *
 * Particle, ExtraData and Custom sources are carried forward from the last frame that wrote them. GroundConstraint is
 * recorded whole every step, so it holds only what the frame recorded. Destroying the particle drops its sources.
 */
namespace UE::ChaosVDToolset::Series
{
	struct FSourceFrame
	{
		int32 SolverFrame = INDEX_NONE;
		int32 ServerFrame = INDEX_NONE;
		bool bResim = false;

		/** False when a Stage was requested and this frame has no stage of that name (Particle then holds end-of-frame state). */
		bool bStageFound = true;

		/** Source name to its carried-forward value. */
		TMap<FString, TSharedRef<FJsonObject>> Sources;

		/** Sources this frame wrote. */
		TSet<FString> WrittenThisFrame;
	};

	struct FUndecodedEntry
	{
		FString Source;
		FString TypePath;
		FString Reason;
	};

	struct FWalkRequest
	{
		int32 SolverId = INDEX_NONE;

		/** INDEX_NONE walks frame scope: the Frame and Custom sources only. */
		int32 ParticleIndex = INDEX_NONE;

		int32 FrameStart = 0;

		/** -1 means the last recorded frame. */
		int32 FrameEnd = -1;

		/** Solver stage name for Particle state. Empty means end of frame. A name that repeats across substeps gives its
		 * last occurrence in the frame. */
		FString Stage;

		/** Source name prefixes to build, e.g. "Particle" or "ExtraData.BagProbe". Empty builds every source. Frame is always built. */
		TArray<FString> WantedSources;
	};

	/**
	 * Calls Visitor once per solver frame in the requested range, in order. Sources carry values written before the range.
	 * Entries that cannot be decoded are reported once each in OutUndecoded.
	 * @return false when the solver does not exist in the recording.
	 */
	bool WalkFrames(FChaosVDRecording& Recording, const FWalkRequest& Request, TFunctionRef<void(const FSourceFrame&)> Visitor, TArray<FUndecodedEntry>& OutUndecoded);

	/** Whether a source is built for this request. A wanted entry matches a source it starts, or a path inside it. */
	bool IsSourceWanted(const FWalkRequest& Request, const FString& SourceName);

	/** Reflection dump of any USTRUCT instance. Property names keep their declared case. */
	TSharedRef<FJsonObject> StructToJson(const UStruct* Struct, const void* Data);

	/** Object channel index of a shape's collision filter, or INDEX_NONE when it has none. */
	int32 GetObjectChannelIndex(const FChaosVDCollisionFilterDataV2& Filter);

	/** Copies every sub-struct the source wrote into the merged wrapper, so a particle write that carries only some
	 * sub-structs keeps the others from earlier writes. CVD playback instead replaces the whole wrapper. */
	void MergeParticleWrapper(const FChaosVDParticleDataWrapper& Source, FChaosVDParticleDataWrapper& Merged, bool& bInOutHasAny);

	/**
	 * Reads one traced extra-data struct the way the CVD details panel does: as its own type when it's a traced struct type,
	 * otherwise as a bag of the fields the recording describes. Null with OutError set on failure.
	 */
	TSharedPtr<FJsonObject> ExtraDataEntryToJson(
		const Chaos::VisualDebugger::FChaosVDExtraDataStructEntry& Entry,
		const TSharedRef<Chaos::VisualDebugger::FChaosVDSerializableNameTable>& NameTable,
		FString& OutError);
}
