// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Optional.h"
#include "NiagaraCommon.h"

class UNiagaraSystem;

/** Stable machine-readable codes explaining how a playback type was resolved. Append only, the names are used by tools. */
enum class ENiagaraPlaybackTypeReasonCode : uint8
{
	/** The system state ends the system (Once or Multiple). */
	SystemStateFinite,
	/** The system state never ends the system (Infinite loop behavior). */
	SystemStateInfinite,
	/** The system has no life cycle module, so it never ends by itself. */
	SystemStateMissing,
	/** The system runs the lightweight fast path which does not apply the system state, so the emitters decide. */
	SystemStateNotApplied,
	/** The emitter ends by itself. */
	EmitterFinite,
	/** The emitter loops forever. */
	EmitterInfiniteLoop,
	/** The emitter loops once with an infinite duration. */
	EmitterInfiniteDuration,
	/** The emitter follows a system state that never ends. */
	EmitterFollowsEndlessSystem,
	/** The emitter manages its own loops but is made inactive when the system state ends the system. */
	EmitterEndedBySystem,
	/** The emitter does not end by itself and ignores the system state ending, so the system never completes. */
	EmitterOutlivesSystem,
	/** The emitter ends but its particles are not proven to die, so with Inactive Response Complete it may never complete. Gives Undefined. */
	ParticlesMayNeverDie,
	/** A module other than the stock state modules writes Emitter.ExecutionState or System.ExecutionState. */
	CustomExecutionStateWriter,
	/** The legacy Emitter Life Cycle module's MaxLoopCount is not a local constant. */
	LegacyLoopCountNotConstant,
	/** More than one module decides the life cycle. */
	MultipleStateModules,
	/** No stock state module was found. */
	NoStateModule,
	/** A life cycle input is linked, dynamic or bound to a parameter where a constant was expected. */
	InputNotConstant,
	/** A life cycle input could not be read or has a value the resolver does not know. */
	InputUnreadable,
	/** The system has no enabled emitters. */
	NoEnabledEmitters,
	/** The system or emitter has no script graph to inspect. */
	MissingGraph,
	/** The stock Complete If Unused module ends the system once it has had no particles for a while, which depends on how the emitters spawn. */
	SystemCompletesWhenUnused,
	/** The emitter manages its own life cycle with Inactive Response Continue, so it never completes and neither does the system. When the Inactive Response is not a constant it gives Undefined. */
	EmitterWaitsForSystem,
	/** The Particle State module never kills the emitter's particles and no other module does, so the emitter never completes. */
	ParticlesNeverDie,
};

/** One reason contributing to a resolved playback type. */
struct FNiagaraPlaybackTypeReason
{
	ENiagaraPlaybackTypeReasonCode Code = ENiagaraPlaybackTypeReasonCode::InputUnreadable;

	/** Unique instance name of the emitter the reason applies to, NAME_None for the system. */
	FName EmitterName;

	FString Text;
};

/** How a single enabled emitter contributes to the system's playback type. */
enum class ENiagaraPlaybackTypeEmitterClass : uint8
{
	/** The emitter ends, by itself or because the system state ends it. */
	Finite,
	/** The emitter never ends by itself. */
	Endless,
	/** The emitter could not be classified. */
	Unclassified,
};

/** The resolved life cycle of one enabled emitter, after the system state has been applied. */
struct FNiagaraPlaybackTypeEmitterResult
{
	/** Unique instance name of the emitter. */
	FName EmitterName;

	ENiagaraPlaybackTypeEmitterClass Class = ENiagaraPlaybackTypeEmitterClass::Unclassified;

	/** The reason that decided the emitter's class. */
	ENiagaraPlaybackTypeReasonCode Code = ENiagaraPlaybackTypeReasonCode::InputUnreadable;

	/** Life cycle settings as read from the asset, empty when they do not apply or could not be read. */
	FString LoopBehavior;
	FString LoopDurationMode;
	FString LifeCycleMode;

	/** Seconds from activation until the emitter has stopped spawning, unset when it could not be worked out. */
	TOptional<float> SpawnEnd;

	/** Seconds from activation until the emitter has stopped and its particles are gone, unset when it could not be worked out. */
	TOptional<float> End;

	/** The longest one of the emitter's particles lives, unset when it could not be worked out or is not what ends a particle. */
	TOptional<float> MaxParticleLifetime;

	/** The emitter's particles are removed as soon as it goes inactive, rather than living out their lifetime. */
	bool bKillsParticlesWhenInactive = false;
};

/** The result of resolving a system's playback type. */
struct FNiagaraPlaybackTypeResult
{
	ENiagaraSystemPlaybackType PlaybackType = ENiagaraSystemPlaybackType::Undefined;

	/** The reason that best explains the playback type. */
	ENiagaraPlaybackTypeReasonCode PrimaryCode = ENiagaraPlaybackTypeReasonCode::InputUnreadable;

	TArray<FNiagaraPlaybackTypeReason> Reasons;

	/** One entry per enabled emitter, in emitter handle order. */
	TArray<FNiagaraPlaybackTypeEmitterResult> Emitters;

	/** Seconds from activation until the last emitter has stopped spawning. Only set for a one shot, and only when every input it depends on is a constant. An upper bound. */
	TOptional<float> SpawnDuration;

	/** Seconds from activation until the system completes. Only set for a one shot, and only when every input it depends on is a constant. An upper bound. */
	TOptional<float> TotalDuration;

	/** Why a duration of a one shot is unset, one line per cause. */
	TArray<FString> DurationIssues;

	bool HasReason(ENiagaraPlaybackTypeReasonCode Code) const
	{
		return Reasons.ContainsByPredicate([Code](const FNiagaraPlaybackTypeReason& Reason) { return Reason.Code == Code; });
	}
};

namespace FNiagaraSystemPlaybackTypeResolver
{
	/**
	 * Works out from the asset whether the system ends by itself, ignoring the system's PlaybackTypeMode.
	 * Only reads the graphs, it never compiles or modifies the system.
	 * Known limits:
	 * - It does not know whether an emitter spawns anything. An emitter whose Particle State module never kills particles is taken as endless even if it never has particles.
	 * - An infinite or very long particle lifetime is not detected.
	 * - A module outside /Niagara that writes the alive attribute is trusted to kill its particles, which is wrong for modules that keep some particles alive on purpose.
	 * - Custom HLSL is matched as text, a write through anything other than an assignment to the full attribute name is missed.
	 * - The result is only as fresh as the last load or compile. A cook that does not load the system, such as an iterative cook of an unchanged package, keeps the value it had.
	 * Known limits of the durations:
	 * - They are read from the stock Emitter State, System State, Spawn Burst Instantaneous and Initialize Particle modules and from lightweight emitters. A float input counts when it is a constant or the stock Uniform Ranged Float.
	 * - An emitter that spawns from events, or that has another module writing the particle lifetime, has no duration.
	 * - Particles killed early, by collision or a kill volume for example, make the system shorter than the total duration.
	 */
	NIAGARAEDITOR_API FNiagaraPlaybackTypeResult Resolve(const UNiagaraSystem& System);
}

/** Stable name of a reason code, for logs and tools. */
NIAGARAEDITOR_API const TCHAR* LexToString(ENiagaraPlaybackTypeReasonCode Code);

/** Stable name of an emitter class, for logs and tools. */
NIAGARAEDITOR_API const TCHAR* LexToString(ENiagaraPlaybackTypeEmitterClass Class);
