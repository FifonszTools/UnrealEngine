// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Guid.h"
#include "Misc/Optional.h"
#include "NiagaraCommon.h"
#include "NiagaraEmitterHandle.h"
#include "UObject/ObjectMacros.h"

#include "NiagaraStackHandle.generated.h"

namespace UE::Niagara::AssetOperations::Private
{
	struct FHandleAccess;
}

/**
 * Identifies one stack of a system or emitter: the ordered modules that run for one script usage, such as an emitter's Particle Update or one of
 * its event handlers.
 *
 * A valid one is made only through the named factories, so it always has what its usage needs: an emitter for an emitter's stacks, and an id
 * for an event handler or simulation stage. A factory given less returns an invalid handle, as the default constructor does, and every
 * operation refuses that. It names its emitter by id and holds nothing of it, so it stays good across renames and version changes of the
 * emitter. The asset operations that take one look the stack up in the system they are given, and refuse a handle whose stack that system
 * does not have. FNiagaraModuleHandle names one module in a stack, FNiagaraDynamicInputHandle one dynamic input on an input of a call in it.
 */
USTRUCT(meta = (PythonType, ScriptName = "NiagaraStackHandle"))
struct FNiagaraStackHandle
{
	GENERATED_BODY()

	FNiagaraStackHandle() = default;

	static FNiagaraStackHandle SystemSpawn()
	{
		return FNiagaraStackHandle(FGuid(), ENiagaraScriptUsage::SystemSpawnScript, FGuid());
	}

	static FNiagaraStackHandle SystemUpdate()
	{
		return FNiagaraStackHandle(FGuid(), ENiagaraScriptUsage::SystemUpdateScript, FGuid());
	}

	static FNiagaraStackHandle EmitterSpawn(const FNiagaraEmitterHandle& Emitter)
	{
		return MakeEmitterStack(Emitter, ENiagaraScriptUsage::EmitterSpawnScript);
	}

	static FNiagaraStackHandle EmitterUpdate(const FNiagaraEmitterHandle& Emitter)
	{
		return MakeEmitterStack(Emitter, ENiagaraScriptUsage::EmitterUpdateScript);
	}

	static FNiagaraStackHandle ParticleSpawn(const FNiagaraEmitterHandle& Emitter)
	{
		return MakeEmitterStack(Emitter, ENiagaraScriptUsage::ParticleSpawnScript);
	}

	static FNiagaraStackHandle ParticleUpdate(const FNiagaraEmitterHandle& Emitter)
	{
		return MakeEmitterStack(Emitter, ENiagaraScriptUsage::ParticleUpdateScript);
	}

	static FNiagaraStackHandle EventHandler(const FNiagaraEmitterHandle& Emitter, const FGuid& EventHandlerId)
	{
		return EventHandlerId.IsValid() ? MakeEmitterStack(Emitter, ENiagaraScriptUsage::ParticleEventScript, EventHandlerId) : FNiagaraStackHandle();
	}

	static FNiagaraStackHandle SimulationStage(const FNiagaraEmitterHandle& Emitter, const FGuid& SimulationStageId)
	{
		return SimulationStageId.IsValid() ? MakeEmitterStack(Emitter, ENiagaraScriptUsage::ParticleSimulationStageScript, SimulationStageId) : FNiagaraStackHandle();
	}

	/**
	 * False for a default-constructed handle, which names no stack, and for one whose emitter or id does not fit its usage, which a script
	 * can assemble from the fields.
	 */
	bool IsValid() const
	{
		switch (Usage)
		{
		case ENiagaraScriptUsage::SystemSpawnScript:
		case ENiagaraScriptUsage::SystemUpdateScript:
			return !EmitterId.IsValid() && !UsageId.IsValid();
		case ENiagaraScriptUsage::EmitterSpawnScript:
		case ENiagaraScriptUsage::EmitterUpdateScript:
		case ENiagaraScriptUsage::ParticleSpawnScript:
		case ENiagaraScriptUsage::ParticleUpdateScript:
			return EmitterId.IsValid() && !UsageId.IsValid();
		case ENiagaraScriptUsage::ParticleEventScript:
		case ENiagaraScriptUsage::ParticleSimulationStageScript:
			return EmitterId.IsValid() && UsageId.IsValid();
		default:
			return false;
		}
	}

	/** Whether it names one of the system's own stacks, which belong to no emitter. */
	bool IsSystemStack() const
	{
		return IsValid() && !EmitterId.IsValid();
	}

	/** Whether it names a stack of Emitter. */
	bool IsStackOf(const FNiagaraEmitterHandle& Emitter) const
	{
		return EmitterId.IsValid() && EmitterId == Emitter.GetId();
	}

	ENiagaraScriptUsage GetUsage() const
	{
		return Usage;
	}

	/** Set only for event handlers and simulation stages. */
	TOptional<FGuid> GetUsageId() const
	{
		return UsageId.IsValid() ? TOptional<FGuid>(UsageId) : TOptional<FGuid>();
	}

	bool operator==(const FNiagaraStackHandle& Other) const
	{
		return EmitterId == Other.EmitterId && Usage == Other.Usage && UsageId == Other.UsageId;
	}

private:
	friend struct UE::Niagara::AssetOperations::Private::FHandleAccess;

	FNiagaraStackHandle(const FGuid& InEmitterId, ENiagaraScriptUsage InUsage, const FGuid& InUsageId)
		: EmitterId(InEmitterId)
		, Usage(InUsage)
		, UsageId(InUsageId)
	{
	}

	static FNiagaraStackHandle MakeEmitterStack(const FNiagaraEmitterHandle& Emitter, ENiagaraScriptUsage InUsage, const FGuid& InUsageId = FGuid())
	{
		return Emitter.GetId().IsValid() ? FNiagaraStackHandle(Emitter.GetId(), InUsage, InUsageId) : FNiagaraStackHandle();
	}

	/** The id of the emitter the stack belongs to; invalid for the system's own stacks. */
	UPROPERTY()
	FGuid EmitterId;

	/** Event handlers and simulation stages share a usage; UsageId tells them apart. Module, which no stack has, marks an invalid handle. */
	UPROPERTY(meta = (PythonReadOnly))
	ENiagaraScriptUsage Usage = ENiagaraScriptUsage::Module;

	/** The event handler's or simulation stage's id; invalid for the other stacks. */
	UPROPERTY(meta = (PythonReadOnly))
	FGuid UsageId;
};

template<>
struct TStructOpsTypeTraits<FNiagaraStackHandle> : public TStructOpsTypeTraitsBase2<FNiagaraStackHandle>
{
	enum
	{
		WithIdenticalViaEquality = true,
	};
};
