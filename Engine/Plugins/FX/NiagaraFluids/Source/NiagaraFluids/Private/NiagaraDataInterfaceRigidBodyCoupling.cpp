// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraDataInterfaceRigidBodyCoupling.h"
#include "NiagaraCompileHashVisitor.h"
#include "NiagaraGpuComputeDispatchInterface.h"
#include "NiagaraShaderParametersBuilder.h"
#include "NiagaraSimStageData.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraTypes.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "UnifiedBuffer.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraDataInterfaceRigidBodyCoupling)

#define LOCTEXT_NAMESPACE "NiagaraDataInterfaceRigidBodyCoupling"

namespace NDIRigidBodyCouplingLocal
{
	constexpr int32 MaxBodies = UNiagaraDataInterfaceRigidBodyCoupling::MaxBodies;

	// Buffer layouts, which must match the shader template
	constexpr int32 RecordSize = 34;		// float4 per body
	constexpr int32 NumPhases = 3;
	constexpr int32 PhaseStride = 33;		// int32 per body and phase

	// The solve's bounds on what a body's velocity may change by in a step are given for a step of this rate, 1/s, and
	// scaled to the step that runs, within these limits (a hitch is not a license for a tenfold jump)
	constexpr float BoundStepRate = 30.f;
	constexpr float MinStepScale = 0.1f;
	constexpr float MaxStepScale = 4.f;

	static const TCHAR* TemplateShaderFilePath = TEXT("/Plugin/FX/NiagaraFluids/Private/NiagaraDataInterfaceRigidBodyCouplingTemplate.ush");

	static const FName NAME_GetMaxBodies("GetMaxBodies");
	static const FName NAME_ExecutionIndexToBodyIndex("ExecutionIndexToBodyIndex");
	static const FName NAME_SetBody("SetBody");
	static const FName NAME_ClearBody("ClearBody");
	static const FName NAME_SetSurfaceMotion("SetSurfaceMotion");
	static const FName NAME_GetBody("GetBody");
	static const FName NAME_GetBodyBox("GetBodyBox");
	static const FName NAME_IsPointInBody("IsPointInBody");
	static const FName NAME_GetTrialVelocity("GetTrialVelocity");
	static const FName NAME_GetTrialAdvance("GetTrialAdvance");
	static const FName NAME_AccumulateBodyForce("AccumulateBodyForce");
	static const FName NAME_WriteTrialVelocity("WriteTrialVelocity");
	static const FName NAME_GetAccumulatedForce("GetAccumulatedForce");
	static const FName NAME_GetFinalVelocity("GetFinalVelocity");
	static const FName NAME_GetConvergence("GetConvergence");

	BEGIN_SHADER_PARAMETER_STRUCT(FShaderParameters, )
		SHADER_PARAMETER(float,								ForcePrecision)
		SHADER_PARAMETER(float,								TorquePrecision)
		SHADER_PARAMETER(float,								VelocityPrecision)
		SHADER_PARAMETER(float,								AngularVelocityPrecision)
		SHADER_PARAMETER(float,								StepScale)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float>,	Records)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<int>,		Phases)
	END_SHADER_PARAMETER_STRUCT()

	struct FPrecisions
	{
		float Force = 0.1f;
		float Torque = 0.01f;
		float Velocity = 10000.f;
		float AngularVelocity = 100000.f;
	};

	// The precisions as they were when the instance started; they reach the render thread once
	struct FInstanceData_GameThread
	{
		FPrecisions Precisions;
	};

	struct FInstanceData_RenderThread
	{
		FPrecisions Precisions;

		// The tick's time step over the step the bounds are given for. Set by the latest game thread tick: ticks
		// dispatched in one render frame share the last one's.
		float StepScale = 1.f;

		// The records persist across ticks, the phases are cleared before every tick's first stage
		TRefCountPtr<FRDGPooledBuffer> PooledRecords;
		TRefCountPtr<FRDGPooledBuffer> PooledPhases;
		FRDGBufferRef RDGRecords = nullptr;
		FRDGBufferUAVRef RDGRecordsUAV = nullptr;
		FRDGBufferRef RDGPhases = nullptr;
		FRDGBufferUAVRef RDGPhasesUAV = nullptr;
		bool bClearPhasesBeforeNextTick = true;
	};

	struct FNDIProxy : public FNiagaraDataInterfaceProxyRW
	{
		void PrepareBuffers(FRDGBuilder& GraphBuilder, FInstanceData_RenderThread& InstanceData)
		{
			if (InstanceData.RDGRecords == nullptr)
			{
				const bool bNewRecords = !InstanceData.PooledRecords.IsValid();
				const FRDGBufferDesc RecordsDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(float), MaxBodies * RecordSize * 4);
				InstanceData.RDGRecords = ResizeBufferIfNeeded(GraphBuilder, InstanceData.PooledRecords, RecordsDesc, TEXT("NiagaraRigidBodyCouplingRecords"));
				InstanceData.RDGRecordsUAV = GraphBuilder.CreateUAV(InstanceData.RDGRecords, PF_R32_FLOAT);
				if (bNewRecords)
				{
					AddClearUAVFloatPass(GraphBuilder, InstanceData.RDGRecordsUAV, 0.f);
				}
			}
			if (InstanceData.RDGPhases == nullptr)
			{
				const FRDGBufferDesc PhasesDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(int32), NumPhases * MaxBodies * PhaseStride);
				InstanceData.RDGPhases = ResizeBufferIfNeeded(GraphBuilder, InstanceData.PooledPhases, PhasesDesc, TEXT("NiagaraRigidBodyCouplingPhases"));
				InstanceData.RDGPhasesUAV = GraphBuilder.CreateUAV(InstanceData.RDGPhases, PF_R32_SINT);
			}
			if (InstanceData.bClearPhasesBeforeNextTick)
			{
				AddClearUAVPass(GraphBuilder, InstanceData.RDGPhasesUAV, 0u);
				InstanceData.bClearPhasesBeforeNextTick = false;
			}
		}

		virtual void GetDispatchArgs(const FNDIGpuComputeDispatchArgsGenContext& Context) override
		{
			Context.SetDirect(uint32(MaxBodies));
		}

		// Drops every body's history. A reset reaches every data interface the restarting emitter's script references:
		// one emitter runs the solve (see the class), a second one's reset would drop its records.
		virtual void ResetData(const FNDIGpuComputeResetContext& Context) override
		{
			if (FInstanceData_RenderThread* InstanceData = PerInstanceData_RenderThread.Find(Context.GetSystemInstanceID()))
			{
				InstanceData->PooledRecords = nullptr;
				InstanceData->RDGRecords = nullptr;
				InstanceData->RDGRecordsUAV = nullptr;
				InstanceData->bClearPhasesBeforeNextTick = true;
			}
		}

		virtual void PreStage(const FNDIGpuComputePreStageContext& Context) override
		{
			if (Context.GetSimStageData().bFirstStage)
			{
				// Every tick starts on empty sums, also the later ticks of a render frame that dispatches several: the
				// buffers stay registered until the frame's final post simulate
				FInstanceData_RenderThread& InstanceData = PerInstanceData_RenderThread.FindOrAdd(Context.GetSystemInstanceID());
				InstanceData.bClearPhasesBeforeNextTick = true;
				PrepareBuffers(Context.GetGraphBuilder(), InstanceData);
			}
		}

		virtual void PostSimulate(const FNDIGpuComputePostSimulateContext& Context) override
		{
			if (!Context.IsFinalPostSimulate())
			{
				return;
			}
			if (FInstanceData_RenderThread* InstanceData = PerInstanceData_RenderThread.Find(Context.GetSystemInstanceID()))
			{
				InstanceData->RDGRecords = nullptr;
				InstanceData->RDGRecordsUAV = nullptr;
				InstanceData->RDGPhases = nullptr;
				InstanceData->RDGPhasesUAV = nullptr;
				InstanceData->bClearPhasesBeforeNextTick = true;
			}
		}

		TMap<FNiagaraSystemInstanceID, FInstanceData_RenderThread> PerInstanceData_RenderThread;
	};
}

UNiagaraDataInterfaceRigidBodyCoupling::UNiagaraDataInterfaceRigidBodyCoupling(FObjectInitializer const& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Proxy.Reset(new NDIRigidBodyCouplingLocal::FNDIProxy());
}

void UNiagaraDataInterfaceRigidBodyCoupling::PostInitProperties()
{
	Super::PostInitProperties();

	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		const ENiagaraTypeRegistryFlags Flags = ENiagaraTypeRegistryFlags::AllowAnyVariable | ENiagaraTypeRegistryFlags::AllowParameter;
		FNiagaraTypeRegistry::Register(FNiagaraTypeDefinition(GetClass()), Flags);
	}
}

#if WITH_EDITORONLY_DATA
void UNiagaraDataInterfaceRigidBodyCoupling::GetFunctionsInternal(TArray<FNiagaraFunctionSignature>& OutFunctions) const
{
	using namespace NDIRigidBodyCouplingLocal;

	const FNiagaraVariable SelfVariable(FNiagaraTypeDefinition(GetClass()), TEXT("RigidBodyCoupling"));
	const FNiagaraVariable BodyVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Body"));
	const FNiagaraVariable IterationVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Iteration"));

	auto AddGpuFunction = [&OutFunctions, &SelfVariable](const FName& Name, const FText& Description, bool bWrite) -> FNiagaraFunctionSignature&
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = Name;
		Sig.SetDescription(Description);
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = bWrite;
		Sig.bRequiresExecPin = bWrite;
		if (bWrite)
		{
			Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		}
		Sig.AddInput(SelfVariable);
		return Sig;
	};

	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_GetMaxBodies, LOCTEXT("GetMaxBodiesDescription", "Number of body records; a stage iterating over this data interface runs one thread per record."), false);
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Max Bodies")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_ExecutionIndexToBodyIndex, LOCTEXT("ExecutionIndexToBodyIndexDescription", "The body record this thread owns in a stage iterating over this data interface."), false);
		Sig.AddOutput(BodyVariable);
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_SetBody, LOCTEXT("SetBodyDescription", "Writes a body's record for this step: pose, oriented box, the velocity it enters the step with, the acceleration it would have out of the fluid (gravity, thrust), mass properties and the added mass the solve relaxes against. The inertia is about the mass axes Inertia Rotation orients, the added mass and the added inertia are per box axis (Rotation is the box's); mass is in the unit the accumulated forces divide by. A record is matched to its body by mass and box alone: call Clear Body when a slot changes hands."), true);
		Sig.AddInput(BodyVariable);
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetPositionDef(), TEXT("Center Of Mass")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetQuatDef(), TEXT("Rotation")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetPositionDef(), TEXT("Box Center")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Box Extent")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Velocity")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Velocity")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("External Acceleration")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Mass")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Inertia")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetQuatDef(), TEXT("Inertia Rotation")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Added Mass")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Added Inertia")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_ClearBody, LOCTEXT("ClearBodyDescription", "Marks a body record empty."), true);
		Sig.AddInput(BodyVariable);
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_SetSurfaceMotion, LOCTEXT("SetSurfaceMotionDescription", "Sets how the water surface at a body moves, world axes: its velocity (cm/s) and its angular velocity (rad/s). The solve's heave and tilt damping and its latency force act on the body's motion against it, so a body rises and pitches with a wave undamped. Zero, which a body has until this is called, is a surface at rest. Call after Set Body."), true);
		Sig.AddInput(BodyVariable);
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Velocity")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Velocity")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_GetBody, LOCTEXT("GetBodyDescription", "A body's center of mass, rotation, the velocities it entered the step with and its mass."), false);
		Sig.AddInput(BodyVariable);
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Valid")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetPositionDef(), TEXT("Center Of Mass")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetQuatDef(), TEXT("Rotation")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Velocity")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Velocity")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Mass")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_GetBodyBox, LOCTEXT("GetBodyBoxDescription", "A body's oriented bounding box."), false);
		Sig.AddInput(BodyVariable);
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Valid")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetPositionDef(), TEXT("Center")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetQuatDef(), TEXT("Rotation")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Extent")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_IsPointInBody, LOCTEXT("IsPointInBodyDescription", "Whether a simulation space position lies inside a body's oriented bounding box."), false);
		Sig.AddInput(BodyVariable);
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetPositionDef(), TEXT("Position")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Inside")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_GetTrialVelocity, LOCTEXT("GetTrialVelocityDescription", "Pass k of the pressure solve: the body's velocity from the force accumulated in pass k and the trial velocity of pass k-1, stepped toward the unrelaxed update per axis. Pass 0 is the warm start from the previous step's result (for a new body a step of Relaxation Scale times M / (M + Ma estimate)); this step's force first acts in pass 1 and from pass 2 the step follows the secant of the residuals, so run at least two passes. External Force and Torque are forces the pressure sums do not carry, added in every pass. While a result is in flight (Lag Frames, 0 for none) the momentum equation starts from the previous step's trial plus Velocity Gain, what the body gained from outside since; the start and the answer stay within Max Start Step of that trial (cm/s for a step of 1/30 s, scaled with the step; a fiftieth of it in rad/s). Heave and Tilt Damping Ratio are fractions of critical for Heave and Tilt Stiffness, applied implicitly per world axis. Every thread gets the same answer; one of them stores it through Write Trial Velocity."), false);
		Sig.AddInput(BodyVariable);
		Sig.AddInput(IterationVariable);
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Delta Time")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Relaxation Scale")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("External Force")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("External Torque")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Velocity Gain")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Velocity Gain")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Lag Frames")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Max Start Step")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Heave Stiffness")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Tilt Stiffness")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Heave Damping Ratio")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Tilt Damping Ratio")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Velocity")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Velocity")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Residual")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Residual")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Step")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Step")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_GetTrialAdvance, LOCTEXT("GetTrialAdvanceDescription", "The distance and angle the body moves while the result in flight lands: it follows the trials Lag Frames later, so it moves with the last Lag Frames trials times Delta Time. Invalid without that much history (the first steps of a body)."), false);
		Sig.AddInput(BodyVariable);
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Lag Frames")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Delta Time")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Valid")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Advance")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Advance")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_AccumulateBodyForce, LOCTEXT("AccumulateBodyForceDescription", "Adds the pressure force of one face on the body in iteration k, with its torque about the center of mass."), true);
		Sig.AddInput(BodyVariable);
		Sig.AddInput(IterationVariable);
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Force")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Torque")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_WriteTrialVelocity, LOCTEXT("WriteTrialVelocityDescription", "From one thread per pass: stores the trial velocity pass k ran with, its residuals and steps, for pass k+1 and the readout, and clears the sums pass k+1 accumulates into. Velocity and AngularVelocity are the trial as it was given to the fluid's boundary; the body's velocity for the step is that plus what the bounds on the boundary cut from the update the pass asked for (Step times Residual), within a bound of its own."), true);
		Sig.AddInput(BodyVariable);
		Sig.AddInput(IterationVariable);
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Velocity")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Velocity")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Residual")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Residual")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Step")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Step")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_GetAccumulatedForce, LOCTEXT("GetAccumulatedForceDescription", "The force and torque accumulated on the body in iteration k and the number of faces that added to it."), false);
		Sig.AddInput(BodyVariable);
		Sig.AddInput(IterationVariable);
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Force")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Torque")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Face Count")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_GetFinalVelocity, LOCTEXT("GetFinalVelocityDescription", "After the solve: the velocity the last pass ended the body with (the trial plus what the trial's bounds cut), or the velocity it entered the step with when no pass ran. Iterations counts the passes."), false);
		Sig.AddInput(BodyVariable);
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Valid")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Velocity")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Velocity")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Iterations")));
	}
	{
		FNiagaraFunctionSignature& Sig = AddGpuFunction(NAME_GetConvergence, LOCTEXT("GetConvergenceDescription", "How the last pass ended: the residual of its update (box axes, inertia axes for the angular one), the relaxation steps it carried on with per axis (M / step - M is the added mass the solve saw) and the faces that pushed on the body, -1 when the pass's sums left their range."), false);
		Sig.AddInput(BodyVariable);
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Residual")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Residual")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Step")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Step")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Face Count")));
	}
}
#endif

int32 UNiagaraDataInterfaceRigidBodyCoupling::PerInstanceDataSize() const
{
	return sizeof(NDIRigidBodyCouplingLocal::FInstanceData_GameThread);
}

bool UNiagaraDataInterfaceRigidBodyCoupling::InitPerInstanceData(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance)
{
	using namespace NDIRigidBodyCouplingLocal;

	FInstanceData_GameThread* InstanceData = new (PerInstanceData) FInstanceData_GameThread();
	InstanceData->Precisions.Force = ForcePrecision;
	InstanceData->Precisions.Torque = TorquePrecision;
	InstanceData->Precisions.Velocity = VelocityPrecision;
	InstanceData->Precisions.AngularVelocity = AngularVelocityPrecision;

	FNDIProxy* RT_Proxy = GetProxyAs<FNDIProxy>();
	ENQUEUE_RENDER_COMMAND(FNDIRigidBodyCoupling_InitInstance)(
		[RT_Proxy, InstanceID = SystemInstance->GetId(), Precisions = InstanceData->Precisions](FRHICommandListImmediate& RHICmdList)
		{
			FInstanceData_RenderThread& TargetData = RT_Proxy->PerInstanceData_RenderThread.FindOrAdd(InstanceID);
			TargetData = FInstanceData_RenderThread();
			TargetData.Precisions = Precisions;
		}
	);
	return true;
}

void UNiagaraDataInterfaceRigidBodyCoupling::DestroyPerInstanceData(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance)
{
	using namespace NDIRigidBodyCouplingLocal;

	FInstanceData_GameThread* InstanceData = static_cast<FInstanceData_GameThread*>(PerInstanceData);
	InstanceData->~FInstanceData_GameThread();

	FNDIProxy* RT_Proxy = GetProxyAs<FNDIProxy>();
	ENQUEUE_RENDER_COMMAND(FNDIRigidBodyCoupling_DestroyInstance)(
		[RT_Proxy, InstanceID = SystemInstance->GetId()](FRHICommandListImmediate& RHICmdList)
		{
			RT_Proxy->PerInstanceData_RenderThread.Remove(InstanceID);
		}
	);
}

bool UNiagaraDataInterfaceRigidBodyCoupling::PerInstanceTick(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance, float DeltaSeconds)
{
	using namespace NDIRigidBodyCouplingLocal;

	FNDIProxy* RT_Proxy = GetProxyAs<FNDIProxy>();
	ENQUEUE_RENDER_COMMAND(FNDIRigidBodyCoupling_TickInstance)(
		[RT_Proxy, InstanceID = SystemInstance->GetId(), StepScale = FMath::Clamp(DeltaSeconds * BoundStepRate, MinStepScale, MaxStepScale)](FRHICommandListImmediate& RHICmdList)
		{
			if (FInstanceData_RenderThread* TargetData = RT_Proxy->PerInstanceData_RenderThread.Find(InstanceID))
			{
				TargetData->StepScale = StepScale;
			}
		}
	);
	return false;
}

bool UNiagaraDataInterfaceRigidBodyCoupling::Equals(const UNiagaraDataInterface* Other) const
{
	if (!Super::Equals(Other))
	{
		return false;
	}
	const UNiagaraDataInterfaceRigidBodyCoupling* OtherTyped = CastChecked<const UNiagaraDataInterfaceRigidBodyCoupling>(Other);
	return
		OtherTyped->ForcePrecision == ForcePrecision &&
		OtherTyped->TorquePrecision == TorquePrecision &&
		OtherTyped->VelocityPrecision == VelocityPrecision &&
		OtherTyped->AngularVelocityPrecision == AngularVelocityPrecision;
}

bool UNiagaraDataInterfaceRigidBodyCoupling::CopyToInternal(UNiagaraDataInterface* Destination) const
{
	if (!Super::CopyToInternal(Destination))
	{
		return false;
	}
	UNiagaraDataInterfaceRigidBodyCoupling* DestinationTyped = CastChecked<UNiagaraDataInterfaceRigidBodyCoupling>(Destination);
	DestinationTyped->ForcePrecision = ForcePrecision;
	DestinationTyped->TorquePrecision = TorquePrecision;
	DestinationTyped->VelocityPrecision = VelocityPrecision;
	DestinationTyped->AngularVelocityPrecision = AngularVelocityPrecision;
	return true;
}

#if WITH_EDITORONLY_DATA
bool UNiagaraDataInterfaceRigidBodyCoupling::AppendCompileHash(FNiagaraCompileHashVisitor* InVisitor) const
{
	if (!Super::AppendCompileHash(InVisitor))
	{
		return false;
	}

	InVisitor->UpdateShaderFile(NDIRigidBodyCouplingLocal::TemplateShaderFilePath);
	InVisitor->UpdateShaderParameters<NDIRigidBodyCouplingLocal::FShaderParameters>();
	return true;
}

void UNiagaraDataInterfaceRigidBodyCoupling::GetParameterDefinitionHLSL(const FNiagaraDataInterfaceGPUParamInfo& ParamInfo, FString& OutHLSL)
{
	const TMap<FString, FStringFormatArg> TemplateArgs =
	{
		{TEXT("ParameterName"), ParamInfo.DataInterfaceHLSLSymbol},
	};
	AppendTemplateHLSL(OutHLSL, NDIRigidBodyCouplingLocal::TemplateShaderFilePath, TemplateArgs);
}

bool UNiagaraDataInterfaceRigidBodyCoupling::GetFunctionHLSL(const FNiagaraDataInterfaceGPUParamInfo& ParamInfo, const FNiagaraDataInterfaceGeneratedFunction& FunctionInfo, int FunctionInstanceIndex, FString& OutHLSL)
{
	using namespace NDIRigidBodyCouplingLocal;

	return
		FunctionInfo.DefinitionName == NAME_GetMaxBodies ||
		FunctionInfo.DefinitionName == NAME_ExecutionIndexToBodyIndex ||
		FunctionInfo.DefinitionName == NAME_SetBody ||
		FunctionInfo.DefinitionName == NAME_ClearBody ||
		FunctionInfo.DefinitionName == NAME_SetSurfaceMotion ||
		FunctionInfo.DefinitionName == NAME_GetBody ||
		FunctionInfo.DefinitionName == NAME_GetBodyBox ||
		FunctionInfo.DefinitionName == NAME_IsPointInBody ||
		FunctionInfo.DefinitionName == NAME_GetTrialVelocity ||
		FunctionInfo.DefinitionName == NAME_GetTrialAdvance ||
		FunctionInfo.DefinitionName == NAME_AccumulateBodyForce ||
		FunctionInfo.DefinitionName == NAME_WriteTrialVelocity ||
		FunctionInfo.DefinitionName == NAME_GetAccumulatedForce ||
		FunctionInfo.DefinitionName == NAME_GetFinalVelocity ||
		FunctionInfo.DefinitionName == NAME_GetConvergence;
}
#endif

void UNiagaraDataInterfaceRigidBodyCoupling::BuildShaderParameters(FNiagaraShaderParametersBuilder& ShaderParametersBuilder) const
{
	ShaderParametersBuilder.AddNestedStruct<NDIRigidBodyCouplingLocal::FShaderParameters>();
}

void UNiagaraDataInterfaceRigidBodyCoupling::SetShaderParameters(const FNiagaraDataInterfaceSetShaderParametersContext& Context) const
{
	using namespace NDIRigidBodyCouplingLocal;

	FNDIProxy& DIProxy = Context.GetProxy<FNDIProxy>();
	FInstanceData_RenderThread& InstanceData = DIProxy.PerInstanceData_RenderThread.FindOrAdd(Context.GetSystemInstanceID());
	DIProxy.PrepareBuffers(Context.GetGraphBuilder(), InstanceData);

	FShaderParameters* ShaderParameters = Context.GetParameterNestedStruct<FShaderParameters>();
	ShaderParameters->ForcePrecision = InstanceData.Precisions.Force;
	ShaderParameters->TorquePrecision = InstanceData.Precisions.Torque;
	ShaderParameters->VelocityPrecision = InstanceData.Precisions.Velocity;
	ShaderParameters->AngularVelocityPrecision = InstanceData.Precisions.AngularVelocity;
	ShaderParameters->StepScale = InstanceData.StepScale;
	ShaderParameters->Records = InstanceData.RDGRecordsUAV;
	ShaderParameters->Phases = InstanceData.RDGPhasesUAV;
}

#undef LOCTEXT_NAMESPACE
