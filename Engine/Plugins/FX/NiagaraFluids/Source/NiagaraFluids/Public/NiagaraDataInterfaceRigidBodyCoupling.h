// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NiagaraDataInterfaceRW.h"

#include "NiagaraDataInterfaceRigidBodyCoupling.generated.h"

struct FNiagaraDataInterfaceGeneratedFunction;
struct FNiagaraFunctionSignature;

/**
 * The body side of an implicit fluid-rigid body coupling, independent of any physics engine. Holds a GPU record per
 * body (mass properties, pose, bounding box, the velocity it entered the step with, the external acceleration on it and
 * an added mass estimate) and a small accumulator the pressure solve reads and writes every iteration, so the body's
 * velocity can be solved together with the pressure instead of integrated from a force read back frames later.
 *
 * Whoever owns the bodies (the Fluid Body Forces data interface for Chaos) fills the records from a stage iterating over
 * this data interface before the solve and reads the final velocities after it. Units are the fluid's: positions in
 * simulation space, mass in whatever unit the accumulated forces divide by (g for forces in dyne).
 *
 * Pass k of the solve runs as three stages: the cells next to a body add the pressure force the previous pass ended
 * with through AccumulateBodyForce(k); then every thread calls GetTrialVelocity(k), which reads that force and the
 * trial velocity of pass k-1 and returns the relaxed update, one thread storing it with WriteTrialVelocity(k), which
 * also clears the phase pass k+1 accumulates into; then the pressure iterations run with the body at the trial
 * velocity. Three rotating phases keep one pass's reads apart from the next one's writes. Pass 0 is the warm start
 * from the previous step, so a solve needs at least two passes.
 *
 * One emitter of a system runs the solve: the records and sums belong to the system instance and are reset and cleared
 * with that emitter's stages, so a second emitter must not reference this data interface.
 */
UCLASS(EditInlineNew, Category = "Physics", CollapseCategories, meta = (DisplayName = "Rigid Body Coupling"))
class UNiagaraDataInterfaceRigidBodyCoupling : public UNiagaraDataInterfaceRWBase
{
	GENERATED_UCLASS_BODY()

public:
	static constexpr int32 MaxBodies = 16;

	/**
	 * Fixed point counts per dyne for the per pass force sums (int32 per body and axis) of a body the size of a small
	 * board; a bigger body's counts are coarser in proportion to the volume of its box, so its sums hold as many of its
	 * weights. A pass whose sum still leaves the range is dropped as a pressure spike.
	 */
	UPROPERTY(EditAnywhere, AdvancedDisplay, Category = "Precision", meta = (ClampMin = "0.000001"))
	float ForcePrecision = 0.1f;

	/** Fixed point counts per dyne cm for the per pass torque sums, coarser for a bigger body by its box's volume and reach. */
	UPROPERTY(EditAnywhere, AdvancedDisplay, Category = "Precision", meta = (ClampMin = "0.000001"))
	float TorquePrecision = 0.01f;

	/** Fixed point counts per cm/s for the trial velocities. */
	UPROPERTY(EditAnywhere, AdvancedDisplay, Category = "Precision", meta = (ClampMin = "0.000001"))
	float VelocityPrecision = 10000.f;

	/** Fixed point counts per rad/s for the trial angular velocities. */
	UPROPERTY(EditAnywhere, AdvancedDisplay, Category = "Precision", meta = (ClampMin = "0.000001"))
	float AngularVelocityPrecision = 100000.f;

	//UObject Interface
	virtual void PostInitProperties() override;
	//UObject Interface End

	//UNiagaraDataInterface Interface
#if WITH_EDITORONLY_DATA
	virtual void GetFunctionsInternal(TArray<FNiagaraFunctionSignature>& OutFunctions) const override;
#endif
	virtual bool CanExecuteOnTarget(ENiagaraSimTarget Target) const override { return Target == ENiagaraSimTarget::GPUComputeSim; }

	virtual int32 PerInstanceDataSize() const override;
	virtual bool InitPerInstanceData(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance) override;
	virtual void DestroyPerInstanceData(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance) override;
	virtual bool HasPreSimulateTick() const override { return true; }
	virtual bool PerInstanceTick(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance, float DeltaSeconds) override;

	virtual bool Equals(const UNiagaraDataInterface* Other) const override;
	virtual bool CopyToInternal(UNiagaraDataInterface* Destination) const override;

#if WITH_EDITORONLY_DATA
	virtual bool AppendCompileHash(FNiagaraCompileHashVisitor* InVisitor) const override;
	virtual void GetParameterDefinitionHLSL(const FNiagaraDataInterfaceGPUParamInfo& ParamInfo, FString& OutHLSL) override;
	virtual bool GetFunctionHLSL(const FNiagaraDataInterfaceGPUParamInfo& ParamInfo, const FNiagaraDataInterfaceGeneratedFunction& FunctionInfo, int FunctionInstanceIndex, FString& OutHLSL) override;
#endif
	virtual void BuildShaderParameters(FNiagaraShaderParametersBuilder& ShaderParametersBuilder) const override;
	virtual void SetShaderParameters(const FNiagaraDataInterfaceSetShaderParametersContext& Context) const override;
	//UNiagaraDataInterface Interface End
};
