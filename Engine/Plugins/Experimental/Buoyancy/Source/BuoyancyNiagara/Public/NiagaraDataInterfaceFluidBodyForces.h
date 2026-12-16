// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "BuoyancyFluidForceSettings.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/EngineTypes.h"
#include "NiagaraDataInterface.h"

#include "NiagaraDataInterfaceFluidBodyForces.generated.h"

struct FNiagaraDataInterfaceGeneratedFunction;
struct FNiagaraFunctionSignature;
struct FVMExternalFunctionBindingInfo;
class FVectorVMExternalFunctionContext;

/**
Couples a GPU fluid simulation to Chaos rigid bodies.
FindBodies (CPU, system script) assigns stable slots to the simulating bodies of the given object type inside the fluid's box.
GPU stages read each slot's pose, bounds, velocities and mass properties, so the fluid can solve the body's velocity together with
its pressure, and accumulate per slot what that solve ended with, the pressure force and torque, the cells touching the body, the
far-field velocity, the water surface around the body and the skin friction. The sums are read back, and the readback callback
hands the result straight to the physics thread (UBuoyancySubsystem::GetOrCreateFluidForceQueue), which holds the latest result for each
body as a velocity target and applies it every physics step until the next one arrives. The hydrostatic stiffness, the added mass
estimate and what the physics thread measured the body gaining from outside the fluid go back to the solve of the next ticks.
The force settings come from the actor owning the system's Niagara component when it has an IBuoyancyFluidForceSettingsProvider
component (a Flip Fluid actor); the properties below are only used when it has none.
One emitter of a system runs the stages that use the data interface: each tick's slot table is handed out at an emitter's first
stage, so a second emitter on the same data interface would take the next tick's.
*/
UCLASS(EditInlineNew, Category = "Physics", CollapseCategories, meta = (DisplayName = "Fluid Body Forces"))
class UNiagaraDataInterfaceFluidBodyForces : public UNiagaraDataInterface
{
	GENERATED_UCLASS_BODY()

public:
	static constexpr int32 MaxSlots = 16;

	/**
	 * Object type a simulating body must have to receive fluid forces; with a trace channel the fluid finds no bodies. Like
	 * the rest of the properties, a fallback for systems without a Flip Fluid actor; see FBuoyancyFluidForceSettings.
	 */
	UPROPERTY(EditAnywhere, Category = "Bodies")
	TEnumAsByte<ECollisionChannel> ObjectChannel = ECC_PhysicsBody;

	/** When false the forces are still computed, read back and logged, and nothing is applied to the bodies (debugging). */
	UPROPERTY(EditAnywhere, Category = "Forces")
	bool bApplyForces = true;

	/** Fixed point counts per dyne s for the GPU impulse sums. Larger is more precise but overflows sooner (int32 per slot). */
	UPROPERTY(EditAnywhere, AdvancedDisplay, Category = "Forces", meta = (ClampMin = "0.000001"))
	float ForcePrecision = 0.1f;

	/** Fixed point counts per dyne cm s for the GPU angular impulse sums. */
	UPROPERTY(EditAnywhere, AdvancedDisplay, Category = "Forces", meta = (ClampMin = "0.000001"))
	float TorquePrecision = 0.01f;

	/**
	 * Stabilization, not physics, off by default: pulls the body's velocity toward the far-field fluid velocity and its
	 * rotation toward rest every physics step, scaled by the submerged fraction. One rate for both, where
	 * FBuoyancyFluidForceSettings has Linear Damping and Angular Damping. 1/s. The pressure force and skin friction carry
	 * the real drag.
	 */
	UPROPERTY(EditAnywhere, Category = "Drag", meta = (ClampMin = "0.0"))
	float WaterDrag = 0.f;

	//UObject Interface
	virtual void PostInitProperties() override;
	//UObject Interface End

	//UNiagaraDataInterface Interface
#if WITH_EDITORONLY_DATA
	virtual void GetFunctionsInternal(TArray<FNiagaraFunctionSignature>& OutFunctions) const override;
#endif
	virtual void GetVMExternalFunction(const FVMExternalFunctionBindingInfo& BindingInfo, void* InstanceData, FVMExternalFunction& OutFunc) override;
	virtual bool CanExecuteOnTarget(ENiagaraSimTarget Target) const override { return true; }

	virtual int32 PerInstanceDataSize() const override;
	virtual bool InitPerInstanceData(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance) override;
	virtual void DestroyPerInstanceData(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance) override;
	virtual bool HasPostSimulateTick() const override { return true; }
	virtual bool PerInstanceTickPostSimulate(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance, float DeltaSeconds) override;
	virtual void ProvidePerInstanceDataForRenderThread(void* DataForRenderThread, void* PerInstanceData, const FNiagaraSystemInstanceID& SystemInstance) override;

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

private:
	void VMFindBodies(FVectorVMExternalFunctionContext& Context);
	void VMGetBodiesBox(FVectorVMExternalFunctionContext& Context);

	/** The owner's provider settings, or this data interface's own properties when the owner has no provider. */
	FBuoyancyFluidForceSettings ResolveSettings(const FNiagaraSystemInstance& SystemInstance) const;
};
