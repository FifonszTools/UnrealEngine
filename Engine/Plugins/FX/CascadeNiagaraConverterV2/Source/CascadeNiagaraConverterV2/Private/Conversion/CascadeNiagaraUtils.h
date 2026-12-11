// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Core/CascadeNiagaraConversionTypes.h"

class UCascadeConvEmitterContext;
class UCascadeConvScriptContext;
class UCascadeConvScriptInput;
class UParticleModule;
class UParticleModuleRequired;
class UParticleModuleTypeDataBase;
class UParticleSystem;
struct FNiagaraEmitterScalabilityOverrides;

namespace CascadeConv::Utils
{
	/** Adds per-quality-level spawn count overrides matching Cascade's QualityLevelSpawnRateScale; returns the number added. */
	int32 AddQualityLevelSpawnCountScale(FNiagaraEmitterScalabilityOverrides& Overrides, float QualityLevelSpawnRateScale);

	/** fx.QualityLevelSpawnRateScaleReferenceLevel at conversion time; the value is baked into the overrides. */
	int32 GetQualityLevelSpawnRateScaleReferenceLevel();

	/** True unless the running conversion chose to ignore the owner scale. */
	bool EmulatesCascadeOwnerScale();

	/**
	 * Cascade multiplies drawn sprite sizes, world-space mesh scales and ribbon widths by the owner scale, and scales a
	 * pre-rotated mesh after its pre-rotation. Binds each renderer to an attribute holding the drawn value, written at the
	 * end of particle spawn, update and every event handler. Call once the emitter's renderers and event handlers are all added.
	 */
	void ApplyCascadeOwnerScaleToRenderers(UCascadeConvEmitterContext* Emitter, const UParticleModuleRequired* Required);

	/**
	 * Cascade draws an emitter without a Parameter Dynamic module with dynamic parameter 0 at (1,0,0,1), or (0,0,0,0) on the GPU;
	 * Niagara draws an unwritten dynamic parameter at the material's defaults. Binds each renderer whose material defaults differ to
	 * Cascade's value. Call once the emitter's renderers are all added.
	 */
	void BindCascadeDefaultDynamicParameter(UCascadeConvEmitterContext* Emitter, TConstArrayView<UParticleModule*> Modules, bool bGpuEmitter);

	/**
	 * Cascade particles with no lifetime never age: their relative time stays 0, so over-life curves hold their first value. Turns off the
	 * lifetime kill and gives them a lifetime long enough that their normalized age stays 0 too (GPU emitters age them over 1000
	 * seconds, as Cascade's GPU simulation does). bKillOnDeactivate lets a deactivation kill them.
	 */
	void MakeParticlesImmortal(UCascadeConvEmitterContext* Emitter, UCascadeConvScriptContext* ParticleStateScript, bool bKillOnDeactivate, bool bGpuEmitter);

	/**
	 * True for a Cascade ribbon with one trail, whose particles all take the lifetime and size the trail's first particle got
	 * (FParticleRibbonEmitterInstance::GetParticleLifetimeAndSize). A zero or missing lifetime is 1 second there, not immortal.
	 */
	bool SharesCascadeTrailLifetimeAndSize(const UParticleModuleTypeDataBase* TypeData);

	/**
	 * The emitter update module that holds the trail's lifetime and width in Emitter.CascadeTrailLifetime and
	 * Emitter.CascadeTrailWidth, taking FirstLifetime and FirstWidth whenever the emitter has no live particles.
	 */
	UCascadeConvScriptContext* FindOrAddCascadeTrailShared(UCascadeConvEmitterContext* Emitter);

	/** Vector transforms between local and simulation space; without the owner scale when emulating Cascade. */
	UCascadeConvScriptInput* TransformLocalToSimulation(UCascadeConvScriptInput* Input);
	UCascadeConvScriptInput* TransformSimulationToLocal(UCascadeConvScriptInput* Input);

	/**
	 * True when the system's delay is drawn per activation (DelayLow..Delay), so converted emitters read the shared draw in
	 * Attr_CascadeSystemDelay; otherwise every emitter adds the constant System->Delay.
	 */
	bool HasRandomSystemDelay(const UParticleSystem* System);

	/** True when the Required module's EmitterRotation is not identity. */
	bool HasEmitterRotation(const UParticleModuleRequired* Required);

	/**
	 * Rotate an emitter-frame vector into the component frame by the Required module's EmitterRotation, matching
	 * Cascade's EmitterToSimulation.TransformVector. Returns Input unchanged when there is no emitter rotation.
	 */
	UCascadeConvScriptInput* RotateByEmitterRotation(UCascadeConvScriptInput* Input, const UParticleModuleRequired* Required);
}
