// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Cadence/CadenceVisualDebugger.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"

class UWorld;
struct FCadenceTrackedState;

#if WITH_CHAOS_VISUAL_DEBUGGER

#include "Chaos/ImplicitObject.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "CoreTypes.h"
#include "Math/IntVector.h"
#include "Math/Vector.h"
#include "Templates/Function.h"
#include "UObject/ObjectKey.h"

class ICadenceStateSource;
class UObject;
class UWorld;
struct FBodyInstance;

namespace UE::Cadence::VD
{
	/**
	 * The body a tracked source's visual debugger data is keyed to, for both its game-thread particle and its records' physics particle. Of the
	 * bodies the source moves (ICadenceStateSource::GetPhysicsBodies_GameThread) that have a particle: an actor's root primitive's, else the
	 * first. Without one, the one ICadenceStateSource::FindRecordsPhysicsBodyForVD names (an entity source: the first body below its entity)
	 * when it has a particle, with bOutBodyIsBelow set when not null. Null when none has. Game thread.
	 */
	const FBodyInstance* FindRecordsBody(const ICadenceStateSource& Source, bool* bOutBodyIsBelow = nullptr);

	/** The CVD particle index of Body's physics particle (its game-thread UniqueIdx), or INDEX_NONE without a body or particle. */
	int32 GetBodyParticleId(const FBodyInstance* Body);

	/**
	 * The game-thread particle World's last opened frame traced for Source (TraceTrackedSourceParticles), whose correlation object is Object
	 * (see Private::ResolveGameThreadParticleId). It answers for that frame until the next one opens, so EndGameThreadFrameRecords, which runs
	 * as the frame closes, gets the frame's particles. INDEX_NONE when the frame traced none for Source. Game thread.
	 */
	int32 GetGameThreadParticleId(const UWorld& World, const ICadenceStateSource& Source, const UObject& Object);

	/**
	 * The entity name Source's input records carry (MakeSourceEntityName), kept on Object's game-thread particle in World once built, so a
	 * recording frame builds no string and looks no name up per driven source. NAME_None when World's track has no particle for Object, which
	 * the caller then names with MakeSourceEntityName. Game thread.
	 */
	FName GetGameThreadEntityName(const UWorld& World, const ICadenceStateSource& Source, const UObject& Object);

	/**
	 * The correction at a rewind slot: the largest distance, cm, between an object's state in Predicted (the client's prediction at the slot) and
	 * its state in Aligned (the server's state once the alignment step aligned it), FCadenceTrackedState::State.X, with that object's name in
	 * OutObjectName. An object in only one of them has nothing to compare and is left out. 0 and an empty name when no object is in both or
	 * none moved. Pure.
	 */
	float MaxSlotCorrection(const TArray<FCadenceTrackedState>& Predicted, const TArray<FCadenceTrackedState>& Aligned, FString& OutObjectName);

	/**
	 * Writes a game-thread resim's outcome onto World's open alignment-step frame: bResimSkipped from bSkipped, and the correction at the rewind
	 * slot (MaxSlotCorrection) between Predicted, the client's predictions at the slot, and Aligned, the same objects' states once the alignment
	 * step aligned them: what cadence.Resim.SkipWithinCm judges. No-op unless an AlignmentStep frame of World's track is open and
	 * traced. Game thread.
	 */
	void SetAlignmentStepOutcome(const UWorld& World, bool bSkipped, const TArray<FCadenceTrackedState>& Predicted, const TArray<FCadenceTrackedState>& Aligned);
}

/** What the input records (CadenceVDRecords.cpp) share with the game-thread track (CadenceVisualDebugger.cpp). */
namespace UE::Cadence::VD::Private
{
	/** World's counters, for the records to move; adds World's track, without a solver id, when it has none yet. Game thread. */
	FCadenceVDStats& FindOrAddStats(const UWorld& World);

	/** World's counters, or null when World has no track, so a caller can count without adding one. Game thread. */
	FCadenceVDStats* FindStats(const UWorld& World);

	/**
	 * A Verse name as it reads in Verse source. Verse mangles a name as "__verse_0x", eight hex digits (a CRC) and an underscore, then the
	 * name: that prefix is removed. Any other name, including one that has the "__verse_0x" prefix with another number of digits, is returned
	 * as it is.
	 */
	FString DemangleVerseName(FName Name);

	/** Called as a traced game-thread frame of World opens: binds the input records' raise sources while the records are on (see UnbindRecords). */
	void BeginGameThreadFrameRecords(const UWorld& World);

	/** The first id of the particle metadata that names game-thread particles: far above any id the engine's recording session counter hands out. */
	inline constexpr uint64 GameThreadMetadataIdBase = uint64(0xCADE) << 48;

	/** One tracked source's particle on its world's game-thread track, kept from frame to frame. */
	struct FCadenceVDSourceParticle
	{
		/** The particle index the source is traced under: its body's (FindRecordsBody) particle index, else SyntheticParticleId. */
		int32 ParticleId = INDEX_NONE;

		/** The hash TraceImplicitObject gave the geometry last traced for it. */
		uint32 GeometryHash = 0;

		/** GameThreadSyntheticParticleBase plus a per-world running index, allocated the first time the source has no body and then kept. */
		int32 SyntheticParticleId = INDEX_NONE;

		/** The box drawn when the source has no body geometry, chosen from its bounds the first time it needs one, so its size does not follow animated bounds. Owned by the default box cache. */
		Chaos::FImplicitObject* DefaultBox = nullptr;

		/** The id of the FChaosVDParticleMetadata that names the particle, unique in the process (GameThreadMetadataIdBase and up). */
		uint64 MetadataId = 0;

		/** The track's recording generation the metadata was last traced in; it is traced again in a new recording. */
		uint32 MetadataRecordingGeneration = 0;

		/** The track's frame serial of the frame that last traced the particle. */
		uint64 TracedFrameSerial = 0;

		/** MakeSourceEntityName of the source, built the first time it is asked for; NAME_None until then. */
		FName EntityName;
	};

	/** What a source's records and particle metadata call its entity: its GetDebugName (an entity source's entity, an actor source's actor), else the object's name. */
	FName MakeSourceEntityName(const ICadenceStateSource& Source, const UObject& Object);

	/** One world's game-thread particles, one per tracked source object, held weakly: an entry whose object is gone is dropped as the next frame traces. */
	class FSourceParticles
	{
	public:
		/** Object's entry, made on first use, with ParticleId BodyParticleId when it is not INDEX_NONE, else the entry's synthetic id (allocated once). */
		FCadenceVDSourceParticle& FindOrAdd(const UObject& Object, int32 BodyParticleId);

		/** Object's entry, or null. */
		const FCadenceVDSourceParticle* Find(const UObject& Object) const;
		FCadenceVDSourceParticle* Find(const UObject& Object);

		/** Drops the entries whose object no longer exists. */
		void RemoveDeadSources();

		int32 Num() const
		{
			return Sources.Num();
		}

	private:
		TMap<TObjectKey<UObject>, FCadenceVDSourceParticle> Sources;
		int32 NextSyntheticIndex = 0;
	};

	/** The boxes body-less sources are drawn with, one instance per half extent rounded to whole centimetres, owned for the cache's life. */
	class FDefaultBoxGeometryCache
	{
	public:
		/** The box centred on the origin with HalfExtentCm rounded to whole centimetres, each at least 1. */
		Chaos::FImplicitObject* FindOrAdd(const FVector& HalfExtentCm);

		int32 Num() const
		{
			return Boxes.Num();
		}

	private:
		TMap<FIntVector, Chaos::FImplicitObjectPtr> Boxes;
	};

	/**
	 * GetGameThreadParticleId's rule over a track's particles, for the frame with serial FrameSerial that traced TracedParticleIds: Object's own
	 * particle when that frame traced it; else the particle of the object Source describes part of (ICadenceStateSource::GetRecordsOwnerObjectForVD:
	 * a <predicts> vars source's entity's transform_component) when that frame traced it; else, for a source traced without a particle (no pose),
	 * the particle that frame traced under GetRecordsBodyParticleId(), which is called only then. INDEX_NONE otherwise.
	 */
	int32 ResolveGameThreadParticleId(const FSourceParticles& Particles, uint64 FrameSerial, const TSet<int32>& TracedParticleIds, const ICadenceStateSource& Source, const UObject& Object,
		TFunctionRef<int32()> GetRecordsBodyParticleId);
}

#else

namespace UE::Cadence::VD
{
	inline float MaxSlotCorrection(const TArray<FCadenceTrackedState>& Predicted, const TArray<FCadenceTrackedState>& Aligned, FString& OutObjectName)
	{
		OutObjectName.Reset();
		return 0.0f;
	}

	inline void SetAlignmentStepOutcome(const UWorld& World, bool bSkipped, const TArray<FCadenceTrackedState>& Predicted, const TArray<FCadenceTrackedState>& Aligned)
	{
	}
}

#endif // WITH_CHAOS_VISUAL_DEBUGGER
