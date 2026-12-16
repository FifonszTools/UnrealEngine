// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NiagaraDataInterfaceFluidBodyForces.h"
#include "HAL/PlatformTime.h"
#include "Misc/LargeWorldRenderPosition.h"
#include "BuoyancyFinComponent.h"
#include "BuoyancyFluidForces.h"
#include "BuoyancyFluidForceSettings.h"
#include "BuoyancySubsystem.h"
#include "Algo/Find.h"
#include "Chaos/GeometryParticlesfwd.h"
#include "CollisionQueryParams.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Containers/StaticArray.h"
#include "CoreGlobals.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "NiagaraCompileHashVisitor.h"
#include "NiagaraGpuComputeDispatchInterface.h"
#include "NiagaraGpuReadbackManager.h"
#include "NiagaraShaderParametersBuilder.h"
#include "NiagaraSimStageData.h"
#include "NiagaraSystemInstance.h"
#include "NiagaraTypes.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "UnifiedBuffer.h"
#include "VectorVM.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NiagaraDataInterfaceFluidBodyForces)

#define LOCTEXT_NAMESPACE "NiagaraDataInterfaceFluidBodyForces"

DEFINE_LOG_CATEGORY_STATIC(LogNiagaraFluidBodyForces, Log, All);

namespace NDIFluidBodyForcesCVars
{
	static bool bLogReadbacks = false;
	static FAutoConsoleVariableRef CVarLogReadbacks(
		TEXT("p.Buoyancy.Fluid.LogReadbacks"),
		bLogReadbacks,
		TEXT("Log every fluid body force readback: when it is enqueued, when it arrives, and which slots it resolves to, for every fluid; a fluid's own setting logs just that fluid"));

}

namespace NDIFluidBodyForcesLocal
{
	constexpr int32 MaxSlots = UNiagaraDataInterfaceFluidBodyForces::MaxSlots;

	// Layout of the force buffer, which must match the shader template: a tick header summed on the GPU, then the per slot sums
	namespace Header
	{
		constexpr int32 TickTime = 0;				// fluid time of the ticks since the last readback, s * TimePrecision
		constexpr int32 TickCount = 1;
	}
	constexpr int32 NumHeaderInts = 2;

	namespace Attribute
	{
		constexpr int32 Impulse = 0;				// xyz, dyne s * ForcePrecision
		constexpr int32 AngularImpulse = 3;			// xyz, dyne cm s * TorquePrecision
		constexpr int32 WetCells = 6;				// fluid cells touching the body
		constexpr int32 DryCells = 7;				// empty cells touching the body
		constexpr int32 FluidVelocity = 8;			// xyz over the wet cells, cm/s * VelocityPrecision
		constexpr int32 WaterplaneArea = 11;		// cm^2 * AreaPrecision
		constexpr int32 WaterplaneMoments = 12;		// yy, xx, xy about the center of mass, cm^4 * MomentPrecision
		constexpr int32 SubmergedMoment = 15;		// cm^4 * MomentPrecision
		constexpr int32 WaterlineHeight = 16;		// over the waterline cells, cm * HeightPrecision * length scale
		constexpr int32 WaterlineCells = 17;
		constexpr int32 FarFieldVelocity = 18;		// xyz over the far-field cells, cm/s * FarFieldVelocityPrecision
		constexpr int32 FarFieldCells = 21;			// fluid cells in the band outside the body's bounding box
		constexpr int32 FrictionImpulse = 22;		// xyz, skin friction, dyne s * ForcePrecision
		constexpr int32 FrictionAngularImpulse = 25;	// xyz, dyne cm s * TorquePrecision
		constexpr int32 DeltaVelocity = 28;			// xyz, the implicit solve's change of the body's velocity, cm/s * DeltaVelocityPrecision
		constexpr int32 DeltaAngularVelocity = 31;	// xyz, rad/s * DeltaAngularVelocityPrecision
		constexpr int32 ImplicitImpulse = 34;		// xyz, the pressure force the implicit solve ended with, dyne s * ForcePrecision
		constexpr int32 ImplicitAngularImpulse = 37;	// xyz, dyne cm s * TorquePrecision
		constexpr int32 ImplicitIterations = 40;	// solve iterations the body went through in the last tick; with zero nothing is applied to the body
		constexpr int32 ImplicitResidual = 41;		// xyz, the residual of the last tick's last pass, box axes, cm/s * DeltaVelocityPrecision
		constexpr int32 ImplicitAngularResidual = 44;	// xyz, inertia axes, rad/s * DeltaAngularVelocityPrecision
		constexpr int32 ImplicitStep = 47;			// xyz, the relaxation step per box axis * StepPrecision
		constexpr int32 ImplicitAngularStep = 50;	// xyz, per inertia axis * StepPrecision
		constexpr int32 ImplicitFaceCount = 53;		// faces that pushed on the body in the last tick's last pass
		constexpr int32 ImplicitOutOfRange = 54;	// ticks in which the solve's force on the body left the range of its sums
		constexpr int32 FarFieldSurfaceHeight = 55;	// over the far-field cells at the free surface, above the surface sums' origin, cm * HeightPrecision * length scale
		constexpr int32 FarFieldSurfaceCells = 56;
		constexpr int32 FarFieldSurfacePosition = 57;	// xy of those cells about that origin, cm * SurfacePositionPrecision * length scale
		constexpr int32 FarFieldSurfaceMoments = 59;	// xx, yy, xy, xz, yz of them, cm^2 * SurfaceMomentPrecision * length scale^2
	}
	constexpr int32 NumAttributes = 64;

	constexpr int32 SlotOffset(int32 Slot)
	{
		return NumHeaderInts + Slot * NumAttributes;
	}

	// Fixed point scales of the sums. Must match the shader template.
	constexpr double TimePrecision = 1000000.0;
	constexpr double VelocityPrecision = 100.0;
	// Coarser than the wetted velocity: thousands of band cells at hundreds of cm/s must fit an int32 over batched ticks
	constexpr double FarFieldVelocityPrecision = 10.0;
	// Finer than the pressure impulses: a facet's friction impulse is thousands of times smaller and would round to zero
	constexpr double FrictionForcePrecision = 100.0;
	constexpr double FrictionTorquePrecision = 10.0;
	constexpr double AreaPrecision = 10.0;
	constexpr double MomentPrecision = 1.0;
	constexpr double HeightPrecision = 10.0;
	constexpr double SurfacePositionPrecision = 10.0;
	constexpr double SurfaceMomentPrecision = 10.0;
	constexpr double DeltaVelocityPrecision = 10000.0;
	constexpr double DeltaAngularVelocityPrecision = 100000.0;
	constexpr double StepPrecision = 10000.0;

	// The emitter lets a body's trial velocity change by this much in one fluid step (its Max Trial Delta Velocity, with
	// 2 rad/s per 100 cm/s for the spin). A gain from outside larger than that would be cut inside the solve and lost,
	// so the trial restarts from the captured velocity instead.
	constexpr double MaxTrialVelocityGain = 100.0;
	constexpr double MaxTrialAngularVelocityGain = 2.0;

	// The physics thread renews a body's feedback every step; one older than this, s, is from before a hitch or a pause
	constexpr double FeedbackMaxAgeSeconds = 0.5;

	// Time constant of the filter on the rate the surface at a body rises with, s: the height is a mean of whole
	// cells and moves by a fraction of a cell from one readback to the next as single columns change
	constexpr float SurfaceVelocityFilterTime = 0.1f;

	// Fewest far-field surface cells a plane is put through for the surface's slope
	constexpr int32 MinSurfaceSlopeCells = 16;

	// The box the sums' precisions are sized for (a 122 x 46 x 12 cm board: its volume, cm^3, and its largest half
	// extent, cm). A bigger body's sums are scaled down in the shader so that they fit an int32; must match the template.
	constexpr float ReferenceVolume = 67344.f;
	constexpr float ReferenceReach = 61.f;

	// Mass properties reach the shader in the fluid's CGS units
	constexpr double KgToG = 1000.0;

	// The fluid works in CGS units (dyne = g cm/s^2), Chaos in kg cm/s^2
	constexpr double DyneToChaosForce = 0.001;

	static const TCHAR* TemplateShaderFilePath = TEXT("/Plugin/Buoyancy/Private/NiagaraDataInterfaceFluidBodyForcesTemplate.ush");

	static const FName NAME_FindBodies("FindBodies");
	static const FName NAME_GetBodiesBox("GetBodiesBox");
	static const FName NAME_GetNumSlots("GetNumSlots");
	static const FName NAME_GetSlotBounds("GetSlotBounds");
	static const FName NAME_AccumulateSlotForce("AccumulateSlotForce");
	static const FName NAME_AccumulateSlotWetCell("AccumulateSlotWetCell");
	static const FName NAME_AccumulateSlotWaterline("AccumulateSlotWaterline");
	static const FName NAME_AccumulateSlotDryCell("AccumulateSlotDryCell");
	static const FName NAME_AccumulateTick("AccumulateTick");
	static const FName NAME_GetFarFieldBand("GetFarFieldBand");
	static const FName NAME_GetSlotBoxDistance("GetSlotBoxDistance");
	static const FName NAME_AccumulateSlotFarFieldCell("AccumulateSlotFarFieldCell");
	static const FName NAME_AccumulateSlotFarFieldSurface("AccumulateSlotFarFieldSurface");
	static const FName NAME_AccumulateSlotSkinFriction("AccumulateSlotSkinFriction");
	static const FName NAME_GetSlotPose("GetSlotPose");
	static const FName NAME_GetSlotVelocity("GetSlotVelocity");
	static const FName NAME_GetSlotMassProperties("GetSlotMassProperties");
	static const FName NAME_GetSlotStiffness("GetSlotStiffness");
	static const FName NAME_GetSlotResultLag("GetSlotResultLag");
	static const FName NAME_GetDampingRatios("GetDampingRatios");
	static const FName NAME_GetSlotSurfaceMotion("GetSlotSurfaceMotion");
	static const FName NAME_GetSlotVelocityGain("GetSlotVelocityGain");
	static const FName NAME_AccumulateSlotDeltaVelocity("AccumulateSlotDeltaVelocity");
	static const FName NAME_AccumulateSlotConvergence("AccumulateSlotConvergence");

	BEGIN_SHADER_PARAMETER_STRUCT(FShaderParameters, )
		SHADER_PARAMETER(int32,							NumSlots)
		SHADER_PARAMETER(float,							ForcePrecision)
		SHADER_PARAMETER(float,							TorquePrecision)
		SHADER_PARAMETER(float,							FarFieldBandMinCells)
		SHADER_PARAMETER(float,							FarFieldBandMaxCells)
		SHADER_PARAMETER(float,							SkinFrictionScale)
		SHADER_PARAMETER(float,							KinematicViscosity)
		SHADER_PARAMETER(float,							HeaveDampingRatio)
		SHADER_PARAMETER(float,							TiltDampingRatio)
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotCenterRadius, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotBoxCenter, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotBoxRotation, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotBoxExtent, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotLinearVelocity, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotAngularVelocity, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotFarFieldVelocity, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotMassInertia, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotMassRotation, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotExternalAcceleration, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotAddedMass, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotAddedInertia, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotStiffness, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotSurfaceVelocity, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotSurfaceAngularVelocity, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotVelocityGain, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotAngularVelocityGain, [MaxSlots])
		SHADER_PARAMETER_ARRAY(FVector4f,				SlotSurfaceSumShift, [MaxSlots])
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<int>,	ForceBuffer)
	END_SHADER_PARAMETER_STRUCT()

	struct FSlot
	{
		TWeakObjectPtr<UPrimitiveComponent> Component;

		// Per body, body setup and scale; the cached pointers are only compared, never dereferenced
		const UPrimitiveComponent* CachedComponent = nullptr;
		const UBodySetup* CachedBodySetup = nullptr;
		FVector CachedScale = FVector::ZeroVector;
		FName DebugName;
		double BodyVolume = 0.0;
	};

	// A slot's body as the fluid sees it in one tick. It travels with the tick's sums to the physics thread, so a result
	// always goes to the body it was computed for, whatever happened to the slot since.
	struct FSlotBody
	{
		Chaos::FSingleParticlePhysicsProxy* Proxy = nullptr;
		Chaos::FUniqueIdx UniqueIdx;
		TWeakPtr<FProxyTimestampBase, ESPMode::ThreadSafe> SyncTimestamp;
		FName DebugName;
		double BodyVolume = 0.0;

		// kg and kg cm^2 about the mass axes, for the added mass estimate
		double Mass = 0.0;
		FVector Inertia = FVector::ZeroVector;

		// World space, cm/s and rad/s: the velocities the fluid solved from
		FVector Velocity = FVector::ZeroVector;
		FVector AngularVelocity = FVector::ZeroVector;

		// World space
		FVector CenterOfMass = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;

		// The body's fins in its frame about the center of mass
		TArray<FBuoyancyFinSpec, TInlineAllocator<4>> Fins;

		// The physics thread's sums of the body's gains from outside as they were read for this tick's solve
		bool bHasExternalBaseline = false;
		FVector ExternalVelocityBaseline = FVector::ZeroVector;
		FVector ExternalAngularVelocityBaseline = FVector::ZeroVector;
		uint32 ExternalBaselineGeneration = 0;
	};

	// Which body a slot's values belong to. A proxy's address can pass to a new body, so the body's timestamp is
	// compared with it. Neither is dereferenced.
	struct FSlotOccupant
	{
		const Chaos::FSingleParticlePhysicsProxy* Proxy = nullptr;
		TWeakPtr<FProxyTimestampBase, ESPMode::ThreadSafe> SyncTimestamp;

		bool IsBody(const FSlotBody& SlotBody) const
		{
			return Proxy != nullptr && Proxy == SlotBody.Proxy && SyncTimestamp == SlotBody.SyncTimestamp;
		}

		void SetBody(const FSlotBody& SlotBody)
		{
			Proxy = SlotBody.Proxy;
			SyncTimestamp = SlotBody.SyncTimestamp;
		}
	};

	// What the shader scaled a slot's sums by, from the same box it was given (GetSlotForceScale and GetSlotLengthScale in
	// the template): forces by the box's volume, lengths by its reach
	struct FSlotScales
	{
		explicit FSlotScales(const FVector4f& BoxExtent)
			: ForceScale(FMath::Min(1.f, ReferenceVolume / FMath::Max(8.f * BoxExtent.X * BoxExtent.Y * BoxExtent.Z, 1.f)))
			, Length(FMath::Min(1.f, ReferenceReach / FMath::Max(FMath::Max(BoxExtent.X, BoxExtent.Y), FMath::Max(BoxExtent.Z, 1.f))))
		{
		}

		double Force() const { return ForceScale; }
		double Torque() const { return ForceScale * Length; }
		double Area() const { return Length * Length; }
		double Moment() const { return Area() * Area(); }
		double FrictionForce() const { return Area(); }
		double FrictionTorque() const { return Area() * Length; }

		double ForceScale = 1.0;
		double Length = 1.0;
	};

	// The last cumulative external velocity gain read from a body's feedback, so each tick hands the solve the gain since
	// the previous tick; the generation changes when the physics thread restarts the sum
	struct FGainMemory
	{
		FVector CumulativeVelocity = FVector::ZeroVector;
		FVector CumulativeAngularVelocity = FVector::ZeroVector;
		uint32 Generation = 0;
		uint64 Frame = 0;
		// The body the sums were read for: a new body at its proxy's address starts over
		TWeakPtr<FProxyTimestampBase, ESPMode::ThreadSafe> SyncTimestamp;
	};

	struct FInstanceData_GameThread
	{
		FNiagaraSystemInstance* SystemInstance = nullptr;
		TWeakObjectPtr<UWorld> World;
		FSlot Slots[MaxSlots];

		// Simulation space center of mass and bounding radius, negative radius for an empty slot
		FVector4f SlotCenterRadius[MaxSlots];
		FSlotBody SlotBodies[MaxSlots];

		// The body's oriented bounding box: simulation space center, rotation quaternion and scaled half extents. The
		// far-field band is measured from it.
		FVector4f SlotBoxCenter[MaxSlots];
		FVector4f SlotBoxRotation[MaxSlots];
		FVector4f SlotBoxExtent[MaxSlots];

		// The body's center of mass velocity (cm/s) and angular velocity (rad/s), world axes, for the skin friction's
		// surface velocity
		FVector4f SlotLinearVelocity[MaxSlots];
		FVector4f SlotAngularVelocity[MaxSlots];

		// Mass properties for the implicit coupling in the fluid's units: inertia about the body's mass axes (g cm^2) with
		// the mass (g) in w, the world rotation of those axes, and the acceleration the body would have out of the fluid
		// (gravity, cm/s^2) with, in w, the lag in frames of the result the physics thread is applying to the body
		FVector4f SlotMassInertia[MaxSlots];
		FVector4f SlotMassRotation[MaxSlots];
		FVector4f SlotExternalAcceleration[MaxSlots];

		// What the body gained from outside since the previous tick (cm/s, rad/s, world axes), from the physics thread
		FVector4f SlotVelocityGain[MaxSlots];
		FVector4f SlotAngularVelocityGain[MaxSlots];
		TMap<const Chaos::FSingleParticlePhysicsProxy*, FGainMemory> GainMemory;

		// Highest used slot + 1
		int32 NumSlots = 0;

		// More bodies than slots at the last FindBodies. The warning is logged when this turns true, not every tick the
		// bodies stay.
		bool bOutOfSlots = false;

		// The Object Channel was a trace channel at the last FindBodies; warned when it turns true, like bOutOfSlots
		bool bInvalidObjectChannel = false;

		// Game frame of the tick the slot table belongs to, and its game time, s
		uint64 FrameNumber = 0;
		double GameTimeSeconds = 0.0;

		// Time step of the last tick, s: GetBodiesBox sweeps that tick's poses over it
		float LastTickSeconds = 0.f;

		// The system's large world tile at the last tick: the simulation space the slots' values above are in
		FVector3f SnapshotLWCTile = FVector3f::ZeroVector;

		// The box the system script asked FindBodies to search this tick, world space. The script can run off the game
		// thread, so the world is searched in the post simulate tick, which is on it.
		bool bFindBodiesRequested = false;
		FVector FindBodiesOrigin = FVector::ZeroVector;
		FQuat FindBodiesRotation = FQuat::Identity;
		FVector FindBodiesExtent = FVector::ZeroVector;

		// Slots that held a body at the last tick
		int32 NumBodies = 0;

		// Invalid in a world without a Buoyancy subsystem
		TWeakPtr<FBuoyancyFluidForceQueue> ForceQueue;
		double GravityMagnitude = 0.0;

		// Resolved every tick from the owner's provider, or the data interface's own properties
		FBuoyancyFluidForceSettings Settings;
	};

	struct FGameToRenderData
	{
		int32 NumSlots = 0;
		uint64 FrameNumber = 0;
		double GameTimeSeconds = 0.0;
		FVector4f SlotCenterRadius[MaxSlots];
		FVector4f SlotBoxCenter[MaxSlots];
		FVector4f SlotBoxRotation[MaxSlots];
		FVector4f SlotBoxExtent[MaxSlots];
		FVector4f SlotLinearVelocity[MaxSlots];
		FVector4f SlotAngularVelocity[MaxSlots];
		FVector4f SlotMassInertia[MaxSlots];
		FVector4f SlotMassRotation[MaxSlots];
		FVector4f SlotExternalAcceleration[MaxSlots];
		FVector4f SlotVelocityGain[MaxSlots];
		FVector4f SlotAngularVelocityGain[MaxSlots];
		FSlotBody SlotBodies[MaxSlots];

		// Turns the read back sums into a result for the physics thread
		uint64 SourceId = 0;
		TWeakPtr<FBuoyancyFluidForceQueue> ForceQueue;
		FBuoyancyFluidForceSettings Settings;
		double GravityMagnitude = 0.0;
	};

	// What the readback log reports once a second; the per-readback lines are Verbose
	struct FReadbackLogWindow
	{
		double StartSeconds = 0.0;
		int32 Arrived = 0;
		int32 Dropped = 0;
		int32 MinLag = 0;
		int32 MaxLag = 0;
		int32 SumLag = 0;
		float MinDuration = 0.f;
		float MaxDuration = 0.f;
	};

	// The latest per slot values the readback callback feeds into the next ticks' shaders: the far-field velocity (w = 1
	// when the band held fluid) for the skin friction, and the added mass and inertia estimates (body axes, g and g cm^2)
	// the implicit coupling relaxes against. Shared so a callback outliving the instance writes nowhere.
	struct FSlotFeedbackCache
	{
		FSlotFeedbackCache()
		{
			for (int32 SlotIndex = 0; SlotIndex < MaxSlots; ++SlotIndex)
			{
				SlotFarFieldVelocity[SlotIndex] = FVector4f(0.f, 0.f, 0.f, 0.f);
				SlotAddedMass[SlotIndex] = FVector4f(0.f, 0.f, 0.f, 0.f);
				SlotAddedInertia[SlotIndex] = FVector4f(0.f, 0.f, 0.f, 0.f);
				SlotStiffness[SlotIndex] = FVector4f(0.f, 0.f, 0.f, 0.f);
				SlotSurfaceFrameNumber[SlotIndex] = MAX_uint64;
				SlotSurfaceSlope[SlotIndex] = FVector2D::ZeroVector;
				SlotSurfaceSlopeFrameNumber[SlotIndex] = MAX_uint64;
				SlotSurfaceAngularVelocity[SlotIndex] = FVector3f::ZeroVector;
			}
		}

		// The body each slot's values were read back for: a slot handed to another body gives the shader nothing until
		// that body's first readback
		FSlotOccupant SlotOccupants[MaxSlots];
		FVector4f SlotFarFieldVelocity[MaxSlots];
		FVector4f SlotAddedMass[MaxSlots];
		FVector4f SlotAddedInertia[MaxSlots];
		// xyz tilt stiffness about the world X and Y axes with the cross term (g cm^2/s^2), w heave stiffness (g/s^2)
		FVector4f SlotStiffness[MaxSlots];
		// The water surface around each slot's body, which the heave and tilt damping and the latency force are held
		// against: its world height, cm, and slopes along world X and Y as of the readback of their frame number, and
		// the filtered rates they change with, cm/s and rad/s about world X and Y. A rate takes two readbacks in a
		// row (LastFrameNumber), so a body that left the fluid starts over.
		double SlotSurfaceHeight[MaxSlots] = {};
		uint64 SlotSurfaceFrameNumber[MaxSlots];
		float SlotSurfaceVelocity[MaxSlots] = {};
		FVector2D SlotSurfaceSlope[MaxSlots];
		uint64 SlotSurfaceSlopeFrameNumber[MaxSlots];
		FVector3f SlotSurfaceAngularVelocity[MaxSlots];
		uint64 LastFrameNumber = 0;
		FReadbackLogWindow LogWindow;
	};

	// Render thread, with the readback log on: folds a readback into the window and prints the window once a second
	void LogReadback(FReadbackLogWindow& Window, const FGameToRenderData& SlotTable, float Duration, int32 NumBodies, bool bDropped)
	{
		const double Now = FPlatformTime::Seconds();
		const int32 Lag = int32(GFrameCounterRenderThread - SlotTable.FrameNumber);
		if (Window.Arrived == 0 && Window.Dropped == 0)
		{
			Window.StartSeconds = Now;
			Window.MinLag = Lag;
			Window.MaxLag = Lag;
			Window.MinDuration = Duration;
			Window.MaxDuration = Duration;
		}
		if (bDropped)
		{
			++Window.Dropped;
		}
		else
		{
			++Window.Arrived;
			Window.SumLag += Lag;
			Window.MinLag = FMath::Min(Window.MinLag, Lag);
			Window.MaxLag = FMath::Max(Window.MaxLag, Lag);
			Window.MinDuration = FMath::Min(Window.MinDuration, Duration);
			Window.MaxDuration = FMath::Max(Window.MaxDuration, Duration);
		}

		const double Elapsed = Now - Window.StartSeconds;
		if (Elapsed >= 1.0)
		{
			UE_LOGF(LogNiagaraFluidBodyForces, Log, "Readbacks over %.1f s: %d arrived, %d dropped, lag %d-%d render frames (mean %.1f), fluid time %.3f-%.3f s each, %d of %d slots on the last",
				Elapsed, Window.Arrived, Window.Dropped, Window.MinLag, Window.MaxLag, Window.Arrived > 0 ? double(Window.SumLag) / Window.Arrived : 0.0, Window.MinDuration, Window.MaxDuration, NumBodies, SlotTable.NumSlots);
			Window = FReadbackLogWindow();
		}
	}

	struct FInstanceData_RenderThread
	{
		// The table of the tick being simulated. Niagara hands a tick's data over when the tick is queued, not when it
		// runs, so queued ticks wait here until their first stage starts.
		FGameToRenderData SlotTable;
		TArray<FGameToRenderData> PendingSlotTables;
		TSharedPtr<FSlotFeedbackCache, ESPMode::ThreadSafe> FeedbackCache;

		TRefCountPtr<FRDGPooledBuffer> PooledBuffer;
		FRDGBufferRef RDGTransientBuffer = nullptr;
		FRDGBufferUAVRef RDGTransientBufferUAV = nullptr;

		// The buffer sums impulses over every tick since the last readback, so ticks batched into one frame are not lost
		bool bClearBeforeNextTick = true;

		// The body whose sums each slot of the buffer holds since its last clear
		FSlotOccupant SummedBodies[MaxSlots];

		// World space: where that body's center of mass was at the first tick the sums hold. The far-field surface
		// samples of every tick up to the readback are summed about it, so they stay in one frame while the body moves.
		TStaticArray<FVector, MaxSlots> SurfaceSumOrigins{ InPlace, FVector::ZeroVector };
	};

	// Whether the tick's table puts a body in a slot whose sums are not that body's: another body's, also when the slot
	// stood empty for ticks in between, or nobody's, when the body came into a slot that was empty at the readback's
	// first tick. The readback's time and tick count cover every tick, so such a body's sums would be read as too little.
	bool HasSlotChangedHands(const FInstanceData_RenderThread& InstanceData)
	{
		for (int32 SlotIndex = 0; SlotIndex < MaxSlots; ++SlotIndex)
		{
			const FSlotBody& SlotBody = InstanceData.SlotTable.SlotBodies[SlotIndex];
			const FSlotOccupant& SummedBody = InstanceData.SummedBodies[SlotIndex];
			if (SlotBody.Proxy != nullptr && !SummedBody.IsBody(SlotBody))
			{
				return true;
			}
		}
		return false;
	}

	// Hydrostatic stiffness from the wetted cells' solid face area vectors s (pointing from the fluid into the body).
	// Closing the wetted surface with the waterplane, the divergence theorem turns sums over the wetted faces into
	// waterplane integrals, with x, y, z relative to the center of mass and zW the waterline height:
	//   waterplane area A = sum(s.z); second moments Iyy = sum(y^2 s.z), Ixx = sum(x^2 s.z), Ixy = sum(x y s.z)
	//   submerged volume moment V (zB - zG) = -sum(z^2 / 2 s.z) + zW^2 / 2 A
	// Heave stiffness is rho g A. Tilt stiffness about the world X and Y axes is the metacentric rho g V GM:
	// rho g (Iyy + V (zB - zG)) and rho g (Ixx + V (zB - zG)) on the diagonal, -rho g Ixy off it.
	void ComputeHydrostaticStiffness(TConstArrayView<int32> SlotSums, const FSlotScales& Scales, double NumTicks, double GravityMagnitude, bool bLog, double& OutHeaveStiffness, FVector& OutTiltStiffness, double& OutWaterplaneArea, FVector& OutWaterplaneMoments, bool& bOutHasWaterline, double& OutWaterlineHeight)
	{
		// The fluid's pressure is kinematic with an implicit density of 1 g/cm^3, the same as for the forces read back
		const double RhoG = DyneToChaosForce * GravityMagnitude;

		const double AreaNorm = 1.0 / (AreaPrecision * Scales.Area() * NumTicks);
		const double MomentNorm = 1.0 / (MomentPrecision * Scales.Moment() * NumTicks);
		const double Area = SlotSums[Attribute::WaterplaneArea] * AreaNorm;
		const double MomentYY = SlotSums[Attribute::WaterplaneMoments + 0] * MomentNorm;
		const double MomentXX = SlotSums[Attribute::WaterplaneMoments + 1] * MomentNorm;
		const double MomentXY = SlotSums[Attribute::WaterplaneMoments + 2] * MomentNorm;
		const int32 WaterlineCells = SlotSums[Attribute::WaterlineCells];
		const double WaterlineHeight = WaterlineCells > 0 ? SlotSums[Attribute::WaterlineHeight] / (HeightPrecision * Scales.Length * WaterlineCells) : 0.0;
		const double SubmergedMoment = -SlotSums[Attribute::SubmergedMoment] * MomentNorm + 0.5 * WaterlineHeight * WaterlineHeight * Area;
		bOutHasWaterline = WaterlineCells > 0;
		OutWaterlineHeight = WaterlineHeight;

		UE_CLOGF(bLog, LogNiagaraFluidBodyForces, Verbose, "Stiffness sums over %d ticks: A %.0f Iyy %.0f Ixx %.0f Ixy %.0f S %.0f zW %.1f (%d waterline cells) -> V(zB-zG) %.0f",
			int32(NumTicks), Area, MomentYY, MomentXX, MomentXY, SlotSums[Attribute::SubmergedMoment] * MomentNorm, WaterlineHeight, WaterlineCells, SubmergedMoment);

		// Other horizontal solids inside a slot's gather region (a tank floor, another body) add to these sums. Never report
		// a negative stiffness: a wrong sign would turn the correction into extra negative damping.
		OutHeaveStiffness = RhoG * FMath::Max(Area, 0.0);
		OutWaterplaneArea = FMath::Max(Area, 0.0);
		OutWaterplaneMoments = FVector(FMath::Max(MomentXX, 0.0), FMath::Max(MomentYY, 0.0), MomentXY);
		const double TiltXX = RhoG * FMath::Max(MomentYY + SubmergedMoment, 0.0);
		const double TiltYY = RhoG * FMath::Max(MomentXX + SubmergedMoment, 0.0);
		const double MaxTiltXY = FMath::Sqrt(TiltXX * TiltYY);
		OutTiltStiffness = FVector(TiltXX, TiltYY, FMath::Clamp(-RhoG * MomentXY, -MaxTiltXY, MaxTiltXY));
	}

	// The slopes along world X and Y of the least squares plane through the far-field band's surface cells (positions
	// about the sums' origin). About the cells' centroid the plane's height drops out and two equations are left.
	// False with too few cells for a plane, or with cells that lie along a line.
	bool ComputeSurfaceSlope(TConstArrayView<int32> SlotSums, const FSlotScales& Scales, FVector2D& OutSlope)
	{
		const double NumCells = SlotSums[Attribute::FarFieldSurfaceCells];
		if (NumCells < MinSurfaceSlopeCells)
		{
			return false;
		}

		const double PositionNorm = 1.0 / (SurfacePositionPrecision * Scales.Length);
		const double MomentNorm = 1.0 / (SurfaceMomentPrecision * Scales.Area());
		const double SumX = SlotSums[Attribute::FarFieldSurfacePosition + 0] * PositionNorm;
		const double SumY = SlotSums[Attribute::FarFieldSurfacePosition + 1] * PositionNorm;
		const double SumZ = SlotSums[Attribute::FarFieldSurfaceHeight] / (HeightPrecision * Scales.Length);
		const int32* Moments = &SlotSums[Attribute::FarFieldSurfaceMoments];
		const double VarianceX = Moments[0] * MomentNorm - SumX * SumX / NumCells;
		const double VarianceY = Moments[1] * MomentNorm - SumY * SumY / NumCells;
		const double CovarianceXY = Moments[2] * MomentNorm - SumX * SumY / NumCells;
		const double CovarianceXZ = Moments[3] * MomentNorm - SumX * SumZ / NumCells;
		const double CovarianceYZ = Moments[4] * MomentNorm - SumY * SumZ / NumCells;
		const double Determinant = VarianceX * VarianceY - CovarianceXY * CovarianceXY;
		if (VarianceX <= 0.0 || VarianceY <= 0.0 || Determinant < 0.01 * VarianceX * VarianceY)
		{
			return false;
		}

		OutSlope.X = (CovarianceXZ * VarianceY - CovarianceYZ * CovarianceXY) / Determinant;
		OutSlope.Y = (CovarianceYZ * VarianceX - CovarianceXZ * CovarianceXY) / Determinant;
		return true;
	}

	// Render thread: turns a readback's sums into forces and hands them to the physics thread. SurfaceSumOrigins is the
	// world point each slot's far-field surface sums are about. OutFeedback, when given, receives each slot's values for
	// the next ticks' shaders.
	void EnqueueReadbackResult(const FGameToRenderData& SlotTable, TConstArrayView<int32> Sums, TConstArrayView<FVector> SurfaceSumOrigins, FSlotFeedbackCache* OutFeedback)
	{
		const TSharedPtr<FBuoyancyFluidForceQueue> ForceQueue = SlotTable.ForceQueue.Pin();
		if (!ForceQueue.IsValid())
		{
			return;
		}

		const FBuoyancyFluidForceSettings& Settings = SlotTable.Settings;
		const bool bLog = NDIFluidBodyForcesCVars::bLogReadbacks || Settings.bLogReadbacks;

		// The fluid summed its own time steps, so batched ticks and skipped stages are accounted for exactly
		const float Duration = float(Sums[Header::TickTime] / TimePrecision);
		const int32 NumTicks = Sums[Header::TickCount];
		if (Settings.ForcePrecision <= 0.f || Settings.TorquePrecision <= 0.f || Duration <= 0.f || NumTicks <= 0)
		{
			UE_CLOGF(bLog, LogNiagaraFluidBodyForces, Warning, "Readback for frame %llu arrived at render frame %llu with no duration, dropped", SlotTable.FrameNumber, GFrameCounterRenderThread);
			if (bLog && OutFeedback != nullptr)
			{
				LogReadback(OutFeedback->LogWindow, SlotTable, 0.f, 0, true);
			}
			return;
		}

		FBuoyancyFluidForceResult Result;
		Result.SourceId = SlotTable.SourceId;
		Result.FrameNumber = SlotTable.FrameNumber;
		Result.GameTimeSeconds = SlotTable.GameTimeSeconds;
		Result.Duration = Duration;
		Result.Settings = SlotTable.Settings;

		for (int32 SlotIndex = 0; SlotIndex < SlotTable.NumSlots; ++SlotIndex)
		{
			const FSlotBody& SlotBody = SlotTable.SlotBodies[SlotIndex];
			if (SlotTable.SlotCenterRadius[SlotIndex].W < 0.f || SlotBody.Proxy == nullptr)
			{
				// an empty slot keeps nothing for a body that comes back to it
				if (OutFeedback != nullptr)
				{
					OutFeedback->SlotOccupants[SlotIndex] = FSlotOccupant();
				}
				continue;
			}

			const int32* SlotSums = &Sums[SlotOffset(SlotIndex)];
			const FSlotScales Scales(SlotTable.SlotBoxExtent[SlotIndex]);
			FBuoyancyFluidBodyForce& BodyForce = Result.Bodies.AddDefaulted_GetRef();
			BodyForce.Proxy = SlotBody.Proxy;
			BodyForce.UniqueIdx = SlotBody.UniqueIdx;
			BodyForce.SyncTimestamp = SlotBody.SyncTimestamp;
			BodyForce.BodyVolume = SlotBody.BodyVolume;
			BodyForce.DebugName = SlotBody.DebugName;
			BodyForce.Fins = SlotBody.Fins;

			// The sums are impulses; report the average force over the ticks they cover
			const int32* Impulse = &SlotSums[Attribute::Impulse];
			const int32* AngularImpulse = &SlotSums[Attribute::AngularImpulse];
			BodyForce.Force = FVector(Impulse[0], Impulse[1], Impulse[2]) * (DyneToChaosForce / (Settings.ForcePrecision * Scales.Force() * Duration));
			BodyForce.Torque = FVector(AngularImpulse[0], AngularImpulse[1], AngularImpulse[2]) * (DyneToChaosForce / (Settings.TorquePrecision * Scales.Torque() * Duration));
			const int32* FrictionImpulse = &SlotSums[Attribute::FrictionImpulse];
			const int32* FrictionAngularImpulse = &SlotSums[Attribute::FrictionAngularImpulse];
			BodyForce.FrictionForce = FVector(FrictionImpulse[0], FrictionImpulse[1], FrictionImpulse[2]) * (DyneToChaosForce / (FrictionForcePrecision * Scales.FrictionForce() * Duration));
			BodyForce.FrictionTorque = FVector(FrictionAngularImpulse[0], FrictionAngularImpulse[1], FrictionAngularImpulse[2]) * (DyneToChaosForce / (FrictionTorquePrecision * Scales.FrictionTorque() * Duration));

			const int32 WetCells = SlotSums[Attribute::WetCells];
			const int32 DryCells = SlotSums[Attribute::DryCells];
			BodyForce.SubmergedFraction = WetCells + DryCells > 0 ? float(WetCells) / float(WetCells + DryCells) : 0.f;
			if (WetCells > 0)
			{
				const int32* FluidVelocity = &SlotSums[Attribute::FluidVelocity];
				BodyForce.FluidVelocity = FVector(FluidVelocity[0], FluidVelocity[1], FluidVelocity[2]) / (VelocityPrecision * WetCells);
			}

			const int32 FarFieldCells = SlotSums[Attribute::FarFieldCells];
			BodyForce.FarFieldCells = FarFieldCells;
			if (FarFieldCells > 0)
			{
				const int32* FarFieldVelocity = &SlotSums[Attribute::FarFieldVelocity];
				BodyForce.FarFieldVelocity = FVector(FarFieldVelocity[0], FarFieldVelocity[1], FarFieldVelocity[2]) / (FarFieldVelocityPrecision * FarFieldCells);
			}
			const bool bSlotKeptBody = OutFeedback != nullptr && OutFeedback->SlotOccupants[SlotIndex].IsBody(SlotBody);
			if (OutFeedback != nullptr)
			{
				OutFeedback->SlotOccupants[SlotIndex].SetBody(SlotBody);
				// The water the next step's skin friction is taken against: the band's, and where the band holds no fluid
				// (a thin sheet) the wetted cells', as for the fins and the damping. Still water would drag a body riding
				// such a sheet back toward rest in the world.
				const FVector& WaterVelocity = FarFieldCells > 0 ? BodyForce.FarFieldVelocity : BodyForce.FluidVelocity;
				OutFeedback->SlotFarFieldVelocity[SlotIndex] = FVector4f(FVector3f(WaterVelocity), FarFieldCells > 0 || WetCells > 0 ? 1.f : 0.f);
			}

			// The stiffness goes back to the solve for its latency correction, the waterplane into the added mass estimate
			BodyForce.FluidFrameCenterOfMass = SlotBody.CenterOfMass;
			BodyForce.FluidFrameRotation = SlotBody.Rotation;
			ComputeHydrostaticStiffness(MakeArrayView(SlotSums, NumAttributes), Scales, FMath::Max(NumTicks, 1), SlotTable.GravityMagnitude, bLog, BodyForce.HeaveStiffness, BodyForce.TiltStiffness, BodyForce.WaterplaneArea, BodyForce.WaterplaneMoments, BodyForce.bHasWaterline, BodyForce.WaterlineHeight);
			BodyForce.bHasFluidFramePose = true;
			if (OutFeedback != nullptr)
			{
				// The surface's world height is the mean over the far-field band's cells at the free surface: enough
				// columns that it moves by a small fraction of a cell at a time, and none of them at the hull, where
				// the cells change with the body's own motion. Taken around the body, so the rate holds the slope the
				// body runs up as well as the water's own rise.
				const int32 SurfaceCells = SlotSums[Attribute::FarFieldSurfaceCells];
				const bool bHasSurface = SurfaceCells > 0;
				const double SurfaceHeight = bHasSurface ? SurfaceSumOrigins[SlotIndex].Z + SlotSums[Attribute::FarFieldSurfaceHeight] / (HeightPrecision * Scales.Length * SurfaceCells) : 0.0;
				const float FilterStep = 1.f - FMath::Exp(-Duration / SurfaceVelocityFilterTime);
				float& SurfaceVelocity = OutFeedback->SlotSurfaceVelocity[SlotIndex];
				if (bHasSurface && bSlotKeptBody && OutFeedback->SlotSurfaceFrameNumber[SlotIndex] == OutFeedback->LastFrameNumber)
				{
					const float SurfaceRate = float((SurfaceHeight - OutFeedback->SlotSurfaceHeight[SlotIndex]) / Duration);
					SurfaceVelocity += (SurfaceRate - SurfaceVelocity) * FilterStep;
				}
				else
				{
					SurfaceVelocity = 0.f;
				}
				OutFeedback->SlotSurfaceHeight[SlotIndex] = SurfaceHeight;
				OutFeedback->SlotSurfaceFrameNumber[SlotIndex] = bHasSurface ? SlotTable.FrameNumber : MAX_uint64;
				BodyForce.WaterlineVelocity = SurfaceVelocity;

				// The same for the surface's tilt: the rate its slopes change with, as the angles' rates. A plane that
				// tilts about +X raises its +Y side, one that tilts about +Y lowers its +X side.
				FVector2D SurfaceSlope = FVector2D::ZeroVector;
				const bool bHasSlope = ComputeSurfaceSlope(MakeArrayView(SlotSums, NumAttributes), Scales, SurfaceSlope);
				FVector3f& SurfaceAngularVelocity = OutFeedback->SlotSurfaceAngularVelocity[SlotIndex];
				if (bHasSlope && bSlotKeptBody && OutFeedback->SlotSurfaceSlopeFrameNumber[SlotIndex] == OutFeedback->LastFrameNumber)
				{
					const FVector2D SlopeRate = (SurfaceSlope - OutFeedback->SlotSurfaceSlope[SlotIndex]) / Duration;
					const FVector3f TiltRate(float(SlopeRate.Y / (1.0 + SurfaceSlope.Y * SurfaceSlope.Y)), float(-SlopeRate.X / (1.0 + SurfaceSlope.X * SurfaceSlope.X)), 0.f);
					SurfaceAngularVelocity += (TiltRate - SurfaceAngularVelocity) * FilterStep;
				}
				else
				{
					SurfaceAngularVelocity = FVector3f::ZeroVector;
				}
				OutFeedback->SlotSurfaceSlope[SlotIndex] = SurfaceSlope;
				OutFeedback->SlotSurfaceSlopeFrameNumber[SlotIndex] = bHasSlope ? SlotTable.FrameNumber : MAX_uint64;
				UE_CLOGF(bLog, LogNiagaraFluidBodyForces, Verbose, "Surface around %ls frame %llu: z %.2f over %d cells, rate %.1f cm/s, slope (%.3f, %.3f), tilt rate (%.3f, %.3f) rad/s",
					*SlotBody.DebugName.ToString(), SlotTable.FrameNumber, SurfaceHeight, SurfaceCells, SurfaceVelocity, SurfaceSlope.X, SurfaceSlope.Y, SurfaceAngularVelocity.X, SurfaceAngularVelocity.Y);
			}
			BodyForce.BodyMass = SlotBody.Mass;
			BodyForce.BodyInertia = SlotBody.Inertia;
			BodyForce.FluidFrameVelocity = SlotBody.Velocity;
			BodyForce.FluidFrameAngularVelocity = SlotBody.AngularVelocity;
			BodyForce.bHasExternalBaseline = SlotBody.bHasExternalBaseline;
			BodyForce.ExternalVelocityBaseline = SlotBody.ExternalVelocityBaseline;
			BodyForce.ExternalAngularVelocityBaseline = SlotBody.ExternalAngularVelocityBaseline;
			BodyForce.ExternalBaselineGeneration = SlotBody.ExternalBaselineGeneration;

			// The velocity change only counts once the solve ran the body; its force is read either way, for the log
			BodyForce.bHasDeltaVelocity = SlotSums[Attribute::ImplicitIterations] > 0;
			{
				const int32* DeltaVelocity = &SlotSums[Attribute::DeltaVelocity];
				const int32* DeltaAngularVelocity = &SlotSums[Attribute::DeltaAngularVelocity];
				const int32* ImplicitImpulse = &SlotSums[Attribute::ImplicitImpulse];
				const int32* ImplicitAngularImpulse = &SlotSums[Attribute::ImplicitAngularImpulse];
				BodyForce.DeltaVelocity = FVector(DeltaVelocity[0], DeltaVelocity[1], DeltaVelocity[2]) / DeltaVelocityPrecision;
				BodyForce.DeltaAngularVelocity = FVector(DeltaAngularVelocity[0], DeltaAngularVelocity[1], DeltaAngularVelocity[2]) / DeltaAngularVelocityPrecision;
				BodyForce.ImplicitForce = FVector(ImplicitImpulse[0], ImplicitImpulse[1], ImplicitImpulse[2]) * (DyneToChaosForce / (Settings.ForcePrecision * Scales.Force() * Duration));
				BodyForce.ImplicitTorque = FVector(ImplicitAngularImpulse[0], ImplicitAngularImpulse[1], ImplicitAngularImpulse[2]) * (DyneToChaosForce / (Settings.TorquePrecision * Scales.Torque() * Duration));

				// The residual and the face count are the last tick's, like the velocity change; the steps are summed
				// over the ticks, so averaged here
				const int32* Residual = &SlotSums[Attribute::ImplicitResidual];
				const int32* AngularResidual = &SlotSums[Attribute::ImplicitAngularResidual];
				const int32* Step = &SlotSums[Attribute::ImplicitStep];
				const int32* AngularStep = &SlotSums[Attribute::ImplicitAngularStep];
				const double TickNorm = 1.0 / FMath::Max(NumTicks, 1);
				BodyForce.ImplicitResidual = FVector(Residual[0], Residual[1], Residual[2]) / DeltaVelocityPrecision;
				BodyForce.ImplicitAngularResidual = FVector(AngularResidual[0], AngularResidual[1], AngularResidual[2]) / DeltaAngularVelocityPrecision;
				BodyForce.ImplicitStep = FVector(Step[0], Step[1], Step[2]) * (TickNorm / StepPrecision);
				BodyForce.ImplicitAngularStep = FVector(AngularStep[0], AngularStep[1], AngularStep[2]) * (TickNorm / StepPrecision);
				BodyForce.ImplicitFaceCount = SlotSums[Attribute::ImplicitFaceCount];
				BodyForce.bImplicitOutOfRange = SlotSums[Attribute::ImplicitOutOfRange] > 0;
			}

			// The estimate the implicit solve starts its relaxation from, in the fluid's units
			if (OutFeedback != nullptr)
			{
				FVector AddedMass;
				FVector AddedInertia;
				BuoyancyFluidForces::ComputeAddedMass(BodyForce, AddedMass, AddedInertia);
				OutFeedback->SlotAddedMass[SlotIndex] = FVector4f(FVector3f(AddedMass * KgToG), 0.f);
				OutFeedback->SlotAddedInertia[SlotIndex] = FVector4f(FVector3f(AddedInertia * KgToG), 0.f);
				OutFeedback->SlotStiffness[SlotIndex] = FVector4f(FVector3f(BodyForce.TiltStiffness * KgToG), float(BodyForce.HeaveStiffness * KgToG));
			}
		}

		if (OutFeedback != nullptr)
		{
			for (int32 SlotIndex = SlotTable.NumSlots; SlotIndex < MaxSlots; ++SlotIndex)
			{
				OutFeedback->SlotOccupants[SlotIndex] = FSlotOccupant();
			}
			OutFeedback->LastFrameNumber = SlotTable.FrameNumber;
		}

		UE_CLOGF(bLog, LogNiagaraFluidBodyForces, Verbose, "Readback for frame %llu arrived at render frame %llu: %.4f s, %d of %d slots",
			SlotTable.FrameNumber, GFrameCounterRenderThread, Duration, Result.Bodies.Num(), SlotTable.NumSlots);
		if (bLog && OutFeedback != nullptr)
		{
			LogReadback(OutFeedback->LogWindow, SlotTable, Duration, Result.Bodies.Num(), false);
		}

		// With Apply Forces off the readback still feeds the next ticks' solve and the log. The result is sent all the
		// same: the physics thread applies nothing of it and lets go of what the bodies hold from before the setting changed
		if (!Result.Bodies.IsEmpty())
		{
			ForceQueue->Enqueue(MoveTemp(Result));
		}
	}

	void FindBodies(FInstanceData_GameThread& InstanceData, UWorld& World, ECollisionChannel ObjectChannel, const FVector& OverlapOrigin, const FQuat& OverlapRotation, const FVector& OverlapExtent)
	{
		// A trace channel is no object type: the query would find nothing with it (and asserts in a debug build)
		const bool bInvalidObjectChannel = !FCollisionObjectQueryParams::IsValidObjectQuery(ObjectChannel);
		if (bInvalidObjectChannel && !InstanceData.bInvalidObjectChannel)
		{
			const USceneComponent* AttachComponent = InstanceData.SystemInstance != nullptr ? InstanceData.SystemInstance->GetAttachComponent() : nullptr;
			UE_LOGF(LogNiagaraFluidBodyForces, Warning, "%ls: Object Channel is a trace channel, not an object type, so the fluid finds no bodies.",
				*GetNameSafe(AttachComponent != nullptr ? AttachComponent->GetOwner() : nullptr));
		}
		InstanceData.bInvalidObjectChannel = bInvalidObjectChannel;
		if (bInvalidObjectChannel)
		{
			for (FSlot& Slot : InstanceData.Slots)
			{
				Slot.Component.Reset();
			}
			InstanceData.bOutOfSlots = false;
			return;
		}

		TArray<FOverlapResult> Overlaps;
		FCollisionObjectQueryParams ObjectParams;
		ObjectParams.AddObjectTypesToQuery(ObjectChannel);
		const FCollisionQueryParams Params(SCENE_QUERY_STAT(NiagaraFluidBodyForces), false);
		World.OverlapMultiByObjectType(Overlaps, OverlapOrigin, OverlapRotation, ObjectParams, FCollisionShape::MakeBox(0.5 * OverlapExtent), Params);

		TArray<UPrimitiveComponent*, TInlineAllocator<MaxSlots>> FoundComponents;
		for (const FOverlapResult& Overlap : Overlaps)
		{
			UPrimitiveComponent* Component = Overlap.GetComponent();
			if (Component != nullptr && Component->IsSimulatingPhysics())
			{
				// One slot per body: a component welded into another's body stands for the component that owns that body,
				// whose own shapes may be of another object type or outside the box
				const FBodyInstance* BodyInstance = Component->GetBodyInstance(NAME_None, true);
				UPrimitiveComponent* BodyComponent = BodyInstance != nullptr ? BodyInstance->OwnerComponent.Get() : nullptr;
				if (BodyComponent != nullptr)
				{
					FoundComponents.AddUnique(BodyComponent);
				}
			}
		}

		// Bodies keep their slot while they stay inside so that slot indices are stable across frames
		for (FSlot& Slot : InstanceData.Slots)
		{
			UPrimitiveComponent* Component = Slot.Component.Get();
			if (Component == nullptr || !FoundComponents.Contains(Component))
			{
				Slot.Component.Reset();
			}
		}

		bool bOutOfSlots = false;
		for (UPrimitiveComponent* Component : FoundComponents)
		{
			if (Algo::FindByPredicate(InstanceData.Slots, [Component](const FSlot& Slot) { return Slot.Component.Get() == Component; }) != nullptr)
			{
				continue;
			}

			FSlot* FreeSlot = Algo::FindByPredicate(InstanceData.Slots, [](const FSlot& Slot) { return !Slot.Component.IsValid(); });
			if (FreeSlot == nullptr)
			{
				bOutOfSlots = true;
				break;
			}

			FreeSlot->Component = Component;
		}

		// A body without a slot gets no force and sinks under plain gravity, which reads as a coupling failure
		if (bOutOfSlots && !InstanceData.bOutOfSlots)
		{
			const USceneComponent* AttachComponent = InstanceData.SystemInstance != nullptr ? InstanceData.SystemInstance->GetAttachComponent() : nullptr;
			UE_LOGF(LogNiagaraFluidBodyForces, Warning, "%ls: %d simulating bodies are inside the fluid's box and there are %d slots. Further bodies get no fluid force until a slot frees up.",
				*GetNameSafe(AttachComponent != nullptr ? AttachComponent->GetOwner() : nullptr), FoundComponents.Num(), MaxSlots);
		}
		InstanceData.bOutOfSlots = bOutOfSlots;
	}

	struct FNDIProxy : public FNiagaraDataInterfaceProxy
	{
		virtual int32 PerInstanceDataPassedToRenderThreadSize() const override { return sizeof(FGameToRenderData); }

		virtual void ConsumePerInstanceDataFromGameThread(void* PerInstanceData, const FNiagaraSystemInstanceID& InstanceID) override
		{
			FGameToRenderData* GameToRenderData = static_cast<FGameToRenderData*>(PerInstanceData);
			PerInstanceData_RenderThread.FindOrAdd(InstanceID).PendingSlotTables.Add(MoveTemp(*GameToRenderData));
			GameToRenderData->~FGameToRenderData();
		}

		void PrepareForceBuffer(FRDGBuilder& GraphBuilder, FInstanceData_RenderThread& InstanceData, bool bClear)
		{
			FRDGBufferDesc BufferDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(int32), NumHeaderInts + MaxSlots * NumAttributes);
			BufferDesc.Usage |= BUF_SourceCopy;
			InstanceData.RDGTransientBuffer = ResizeBufferIfNeeded(GraphBuilder, InstanceData.PooledBuffer, BufferDesc, TEXT("NiagaraFluidBodyForces"));
			InstanceData.RDGTransientBufferUAV = GraphBuilder.CreateUAV(InstanceData.RDGTransientBuffer, PF_R32_SINT);
			if (bClear)
			{
				AddClearUAVPass(GraphBuilder, InstanceData.RDGTransientBufferUAV, 0u);
				for (FSlotOccupant& SummedBody : InstanceData.SummedBodies)
				{
					SummedBody = FSlotOccupant();
				}
			}
			for (int32 SlotIndex = 0; SlotIndex < MaxSlots; ++SlotIndex)
			{
				const FSlotBody& SlotBody = InstanceData.SlotTable.SlotBodies[SlotIndex];
				if (SlotBody.Proxy != nullptr && !InstanceData.SummedBodies[SlotIndex].IsBody(SlotBody))
				{
					InstanceData.SummedBodies[SlotIndex].SetBody(SlotBody);
					InstanceData.SurfaceSumOrigins[SlotIndex] = SlotBody.CenterOfMass;
				}
			}
		}

		virtual void PreStage(const FNDIGpuComputePreStageContext& Context) override
		{
			if (Context.GetSimStageData().bFirstStage)
			{
				FInstanceData_RenderThread& InstanceData = PerInstanceData_RenderThread.FindOrAdd(Context.GetSystemInstanceID());
				if (!InstanceData.PendingSlotTables.IsEmpty())
				{
					InstanceData.SlotTable = MoveTemp(InstanceData.PendingSlotTables[0]);
					InstanceData.PendingSlotTables.RemoveAt(0, EAllowShrinking::No);
				}
				// The sums are read back with the last tick's table: when a slot changes hands between the ticks of one
				// frame, the earlier ticks' sums go, or the new body would get the old one's, or its own over fewer ticks
				// than the readback counts
				const bool bClear = InstanceData.bClearBeforeNextTick || HasSlotChangedHands(InstanceData);
				PrepareForceBuffer(Context.GetGraphBuilder(), InstanceData, bClear);
				InstanceData.bClearBeforeNextTick = false;
			}
		}

		virtual void PostSimulate(const FNDIGpuComputePostSimulateContext& Context) override
		{
			if (!Context.IsFinalPostSimulate())
			{
				return;
			}

			const FNiagaraSystemInstanceID SystemInstanceID = Context.GetSystemInstanceID();
			FInstanceData_RenderThread* InstanceData = PerInstanceData_RenderThread.Find(SystemInstanceID);
			if (InstanceData == nullptr)
			{
				return;
			}

			// Without a body there is no readback: drop what the slots last read back, so a body that returns does not
			// start from it. A readback still in flight finds the cache gone and writes nowhere.
			if (InstanceData->SlotTable.NumSlots == 0)
			{
				InstanceData->FeedbackCache.Reset();
			}

			FNiagaraGpuReadbackManager* ReadbackManager = Context.GetComputeDispatchInterface().GetGpuReadbackManager();
			UE_CLOGF((NDIFluidBodyForcesCVars::bLogReadbacks || InstanceData->SlotTable.Settings.bLogReadbacks) && InstanceData->SlotTable.NumSlots > 0, LogNiagaraFluidBodyForces, Verbose, "Final post simulate for frame %llu: buffer %d, %d slots",
				InstanceData->SlotTable.FrameNumber, InstanceData->RDGTransientBuffer != nullptr, InstanceData->SlotTable.NumSlots);
			if (InstanceData->RDGTransientBuffer != nullptr && InstanceData->SlotTable.NumSlots > 0 && ReadbackManager != nullptr)
			{
				if (!InstanceData->FeedbackCache.IsValid())
				{
					InstanceData->FeedbackCache = MakeShared<FSlotFeedbackCache, ESPMode::ThreadSafe>();
				}
				const uint32 NumBytes = SlotOffset(InstanceData->SlotTable.NumSlots) * sizeof(int32);
				ReadbackManager->EnqueueReadback(
					Context.GetGraphBuilder(),
					InstanceData->RDGTransientBuffer,
					0,
					NumBytes,
					[SlotTable=InstanceData->SlotTable, SurfaceSumOrigins=InstanceData->SurfaceSumOrigins, NumBytes, WeakFeedbackCache=TWeakPtr<FSlotFeedbackCache, ESPMode::ThreadSafe>(InstanceData->FeedbackCache)](TConstArrayView<TPair<void*, uint32>> ReadbackData)
					{
						if (ReadbackData.Num() == 1 && ReadbackData[0].Key != nullptr && ReadbackData[0].Value >= NumBytes)
						{
							const TSharedPtr<FSlotFeedbackCache, ESPMode::ThreadSafe> FeedbackCache = WeakFeedbackCache.Pin();
							EnqueueReadbackResult(SlotTable, MakeArrayView(static_cast<const int32*>(ReadbackData[0].Key), int32(NumBytes / sizeof(int32))), MakeArrayView(SurfaceSumOrigins), FeedbackCache.Get());
						}
					}
				);
			}

			// Every tick queued for this frame has run by now, so tables still waiting belong to ticks that were dropped
			InstanceData->PendingSlotTables.Reset();
			InstanceData->RDGTransientBuffer = nullptr;
			InstanceData->RDGTransientBufferUAV = nullptr;
			InstanceData->bClearBeforeNextTick = true;
		}

		TMap<FNiagaraSystemInstanceID, FInstanceData_RenderThread> PerInstanceData_RenderThread;
	};
}

UNiagaraDataInterfaceFluidBodyForces::UNiagaraDataInterfaceFluidBodyForces(FObjectInitializer const& ObjectInitializer)
	: Super(ObjectInitializer)
{
	Proxy.Reset(new NDIFluidBodyForcesLocal::FNDIProxy());
}

void UNiagaraDataInterfaceFluidBodyForces::PostInitProperties()
{
	Super::PostInitProperties();

	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		const ENiagaraTypeRegistryFlags Flags = ENiagaraTypeRegistryFlags::AllowAnyVariable | ENiagaraTypeRegistryFlags::AllowParameter;
		FNiagaraTypeRegistry::Register(FNiagaraTypeDefinition(GetClass()), Flags);
	}
}

#if WITH_EDITORONLY_DATA
void UNiagaraDataInterfaceFluidBodyForces::GetFunctionsInternal(TArray<FNiagaraFunctionSignature>& OutFunctions) const
{
	using namespace NDIFluidBodyForcesLocal;

	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_FindBodies;
		Sig.SetDescription(LOCTEXT("FindBodiesDescription", "Overlaps the box with the world and assigns a stable slot to every simulating body of the Object Channel type inside it, for as many bodies as the data interface has slots; a body without a slot gets no fluid force. The overlap is a scene query, so a body needs query collision (Physics Only collision is not found), and a body is a component's own: of a skeletal mesh, its root body. Call from the system script with the fluid's grid box. The world is searched on the game thread once the tick's scripts have run, before the bodies' poses are captured for the tick; Num Bodies is the count of the tick before."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bRequiresExecPin = true;
		Sig.bSupportsCPU = true;
		Sig.bSupportsGPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetPositionDef(), TEXT("Overlap Origin")), LOCTEXT("OverlapOriginDescription", "Center of the overlap box."));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetQuatDef(), TEXT("Overlap Rotation")), LOCTEXT("OverlapRotationDescription", "Rotation of the overlap box."));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Overlap Extent")), LOCTEXT("OverlapExtentDescription", "Full size of the overlap box."));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Num Bodies")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetBodiesBox;
		Sig.SetDescription(LOCTEXT("GetBodiesBoxDescription", "The part of the given box that holds the oriented bounding box of every slot's body, as fractions of the box along its own axes (0 to 1 inside it, not clamped). With the fluid's box, as FindBodies takes it, these are the grid's unit coordinates, so a stage can be dispatched over the bodies' cells only. The poses are the previous tick's, swept along each body's velocity over a tick; a body FindBodies has just found joins with the next tick. Not valid while no slot holds a body."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = true;
		Sig.bSupportsGPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetPositionDef(), TEXT("Box Origin")), LOCTEXT("BodiesBoxOriginDescription", "Center of the box."));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetQuatDef(), TEXT("Box Rotation")), LOCTEXT("BodiesBoxRotationDescription", "Rotation of the box."));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Box Extent")), LOCTEXT("BodiesBoxExtentDescription", "Full size of the box."));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Valid")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Min")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Max")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetNumSlots;
		Sig.SetDescription(LOCTEXT("GetNumSlotsDescription", "Number of slots to iterate (highest used slot + 1). Slots in between may be empty."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Num Slots")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetSlotBounds;
		Sig.SetDescription(LOCTEXT("GetSlotBoundsDescription", "Center of mass and bounding radius of the body in a slot, from this frame's game thread snapshot."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Valid")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetPositionDef(), TEXT("Center Of Mass")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Radius")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_AccumulateSlotForce;
		Sig.SetDescription(LOCTEXT("AccumulateSlotForceDescription", "Adds a world space force (dyne) and torque about the slot's center of mass (dyne cm) to the slot's sums, as impulses over the tick's time step."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = true;
		Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Force")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Torque")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Delta Time")), LOCTEXT("ForceDeltaTimeDescription", "The fluid's time step for this tick (s), e.g. Engine.DeltaTime."));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_AccumulateSlotWetCell;
		Sig.SetDescription(LOCTEXT("AccumulateSlotWetCellDescription", "Adds a fluid cell touching the body in the slot: its solid faces give the hydrostatic stiffness, and the cell counts toward the submerged fraction and the mean fluid velocity next to the body."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = true;
		Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Waterplane Area")), LOCTEXT("WaterplaneAreaDescription", "Sum over the cell's solid faces of the world z component of face area times normal, normals pointing from the fluid into the body (cm^2)."));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Waterplane Moments")), LOCTEXT("WaterplaneMomentsDescription", "Sum over the faces of (y^2, x^2, x y) times the face's z area, with x, y the face centroid relative to the slot's center of mass (cm^4)."));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Submerged Moment")), LOCTEXT("SubmergedMomentDescription", "Sum over the faces of z^2 / 2 times the face's z area, with z the face centroid height relative to the slot's center of mass (cm^4)."));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Fluid Velocity")), LOCTEXT("FluidVelocityDescription", "World space fluid velocity in the cell (cm/s)."));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_AccumulateSlotWaterline;
		Sig.SetDescription(LOCTEXT("AccumulateSlotWaterlineDescription", "Adds a sample of the free surface where it meets the body in the slot, for the hydrostatic stiffness. Call for wet cells with an empty cell above."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = true;
		Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Height")), LOCTEXT("WaterlineHeightDescription", "Height of the free surface above the slot's center of mass (cm)."));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_AccumulateSlotDryCell;
		Sig.SetDescription(LOCTEXT("AccumulateSlotDryCellDescription", "Counts an empty cell touching the body in the slot. With the wet cells this gives the submerged fraction of the body's boundary."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = true;
		Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_AccumulateTick;
		Sig.SetDescription(LOCTEXT("AccumulateTickDescription", "Records the fluid time step of this tick so the readback knows the fluid time its sums cover. Call once per tick, from a single thread (e.g. grid cell 0), in the same stage as the Accumulate calls."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = true;
		Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Delta Time")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetFarFieldBand;
		Sig.SetDescription(LOCTEXT("GetFarFieldBandDescription", "The band of fluid outside each body's bounding box that the far-field velocity is averaged over, as distances in cells. Multiply by the cell size before comparing with GetSlotBoxDistance."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Min Cells")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Max Cells")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetSlotBoxDistance;
		Sig.SetDescription(LOCTEXT("GetSlotBoxDistanceDescription", "Signed distance from a position to the oriented bounding box of the body in a slot (negative inside), from this frame's game thread snapshot. Far away for an empty slot."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetPositionDef(), TEXT("Position")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Distance")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetSlotPose;
		Sig.SetDescription(LOCTEXT("GetSlotPoseDescription", "The oriented bounding box of the body in a slot, from this frame's game thread snapshot: its rotation, center and half extents."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Valid")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetQuatDef(), TEXT("Rotation")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetPositionDef(), TEXT("Box Center")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Box Extent")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetSlotVelocity;
		Sig.SetDescription(LOCTEXT("GetSlotVelocityDescription", "The center of mass velocity (cm/s) and angular velocity (rad/s) of the body in a slot, world axes, from this frame's game thread snapshot."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Linear Velocity")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Velocity")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetSlotMassProperties;
		Sig.SetDescription(LOCTEXT("GetSlotMassPropertiesDescription", "Mass properties of the body in a slot for the implicit coupling, in the fluid's units: mass (g), inertia about the body's mass axes (g cm^2) with the world rotation of those axes, the acceleration the body would have out of the fluid (cm/s^2), and the added mass and inertia estimates (body axes, g and g cm^2) from the previous readback."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Mass")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Inertia")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetQuatDef(), TEXT("Inertia Rotation")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("External Acceleration")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Added Mass")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Added Inertia")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetSlotStiffness;
		Sig.SetDescription(LOCTEXT("GetSlotStiffnessDescription", "Hydrostatic stiffness of the body in a slot from the previous readback, in the fluid's units: heave -dFz/dz (g/s^2) and tilt -dT/dTheta about the world X and Y axes with the cross term (g cm^2/s^2). The implicit solve predicts the force change over the readback latency with it."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Heave Stiffness")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Tilt Stiffness")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetSlotResultLag;
		Sig.SetDescription(LOCTEXT("GetSlotResultLagDescription", "How many frames behind the fluid the physics thread is for the body in a slot: the lag of the result it is applying, 0 when it applies none and for a body a contact holds. With a lag the implicit solve starts each step from the velocity it solved that many steps back, with 0 from the velocity the body was captured with."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Lag Frames")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetDampingRatios;
		Sig.SetDescription(LOCTEXT("GetDampingRatiosDescription", "The fluid's heave and tilt damping ratios (fractions of critical), for the implicit damping of the body solve."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Heave Damping Ratio")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Tilt Damping Ratio")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetSlotSurfaceMotion;
		Sig.SetDescription(LOCTEXT("GetSlotSurfaceMotionDescription", "How the water surface around the body in a slot moved up to the previous readback, world axes: the rate it rose with (cm/s) and tilted with about X and Y (rad/s). The solve's heave and tilt damping and its latency force act against it, so a body's own bob is damped and its rise with a wave is not. Zero until two readbacks in a row have found the surface."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Velocity")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Velocity")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_GetSlotVelocityGain;
		Sig.SetDescription(LOCTEXT("GetSlotVelocityGainDescription", "What the body in a slot gained from outside since the previous tick, world axes (cm/s, rad/s), as the physics thread measured it: its velocity change beyond the fluid's, gravity's and that of the forces the solve is told (pushes, impacts). The implicit solve adds it to the velocity it starts from. Zero for a body a contact holds."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Velocity Gain")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Velocity Gain")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_AccumulateSlotDeltaVelocity;
		Sig.SetDescription(LOCTEXT("AccumulateSlotDeltaVelocityDescription", "The implicit coupling's result for the body in the slot this tick: the velocity (cm/s) and angular velocity (rad/s) the solve ended the body with less the ones it was captured with (stored, so the last tick of a readback counts), the pressure force (dyne) and torque (dyne cm) it ended with, summed as impulses, and the solve iterations the body went through. Call once per tick and body. With no iterations the physics thread applies nothing to the body."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = true;
		Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Delta Velocity")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Delta Angular Velocity")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Force")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Torque")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Iterations")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Delta Time")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_AccumulateSlotConvergence;
		Sig.SetDescription(LOCTEXT("AccumulateSlotConvergenceDescription", "How the implicit solve's last pass ended for the body in the slot: the residual of its update (cm/s, box axes; rad/s, inertia axes) and the relaxation step per axis (M / step - M is the added mass the solve saw), both for the log, and the faces that pushed. With no face the physics thread leaves the body to Chaos; -1 says the solve's force left the range of its sums and was dropped. Call once per tick and body, with Accumulate Slot Delta Velocity."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = true;
		Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Residual")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Residual")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Step")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Angular Step")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Face Count")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_AccumulateSlotSkinFriction;
		Sig.SetDescription(LOCTEXT("AccumulateSlotSkinFrictionDescription", "Adds the skin friction of one wetted facet of the body in the slot: ITTC-57 on the body's length, on the tangential part of the far-field velocity (from the previous readback) relative to the facet's own velocity. Call per wetted cell with the hull point relative to the center of mass and the cell's solid face area vector (fluid into body); the impulses go to their own sums."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = true;
		Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Hull Point")), LOCTEXT("FrictionHullPointDescription", "The facet's position relative to the slot's center of mass (cm)."));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Solid Face Area")), LOCTEXT("FrictionSolidFaceAreaDescription", "The cell's solid face area vector, pointing from the fluid into the body (cm^2)."));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetFloatDef(), TEXT("Delta Time")));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_AccumulateSlotFarFieldCell;
		Sig.SetDescription(LOCTEXT("AccumulateSlotFarFieldCellDescription", "Adds a fluid cell inside the far-field band of the body in the slot. The mean velocity over these cells is what the drag is relative to."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = true;
		Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Fluid Velocity")), LOCTEXT("FarFieldVelocityDescription", "World space fluid velocity in the cell (cm/s)."));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
	{
		FNiagaraFunctionSignature& Sig = OutFunctions.AddDefaulted_GetRef();
		Sig.Name = NAME_AccumulateSlotFarFieldSurface;
		Sig.SetDescription(LOCTEXT("AccumulateSlotFarFieldSurfaceDescription", "Adds a cell of the far-field band of the body in the slot that has the free surface over it (its upper neighbor is empty). The plane through these cells is the water surface around the body, whose motion the heave and tilt damping are held against."));
		Sig.bMemberFunction = true;
		Sig.bRequiresContext = false;
		Sig.bSupportsCPU = false;
		Sig.bWriteFunction = true;
		Sig.ModuleUsageBitmask = ENiagaraScriptUsageMask::Particle;
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition(GetClass()), TEXT("FluidBodyForces")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetIntDef(), TEXT("Slot")));
		Sig.AddInput(FNiagaraVariable(FNiagaraTypeDefinition::GetVec3Def(), TEXT("Offset")), LOCTEXT("FarFieldSurfaceOffsetDescription", "The point of the free surface over the cell relative to the slot's center of mass, world axes (cm)."));
		Sig.AddOutput(FNiagaraVariable(FNiagaraTypeDefinition::GetBoolDef(), TEXT("Success")));
	}
}
#endif

void UNiagaraDataInterfaceFluidBodyForces::GetVMExternalFunction(const FVMExternalFunctionBindingInfo& BindingInfo, void* InstanceData, FVMExternalFunction& OutFunc)
{
	if (BindingInfo.Name == NDIFluidBodyForcesLocal::NAME_FindBodies)
	{
		OutFunc = FVMExternalFunction::CreateUObject(this, &UNiagaraDataInterfaceFluidBodyForces::VMFindBodies);
	}
	else if (BindingInfo.Name == NDIFluidBodyForcesLocal::NAME_GetBodiesBox)
	{
		OutFunc = FVMExternalFunction::CreateUObject(this, &UNiagaraDataInterfaceFluidBodyForces::VMGetBodiesBox);
	}
}

void UNiagaraDataInterfaceFluidBodyForces::VMFindBodies(FVectorVMExternalFunctionContext& Context)
{
	using namespace NDIFluidBodyForcesLocal;

	VectorVM::FUserPtrHandler<FInstanceData_GameThread> InstanceData(Context);
	FNDIInputParam<FNiagaraPosition> InOverlapOrigin(Context);
	FNDIInputParam<FQuat4f> InOverlapRotation(Context);
	FNDIInputParam<FVector3f> InOverlapExtent(Context);
	FNDIOutputParam<int32> OutNumBodies(Context);

	const FNiagaraLWCConverter LWCConverter = InstanceData->SystemInstance->GetLWCConverter();

	for (int32 InstanceIndex = 0; InstanceIndex < Context.GetNumInstances(); ++InstanceIndex)
	{
		const FNiagaraPosition OverlapOrigin = InOverlapOrigin.GetAndAdvance();
		const FQuat4f OverlapRotation = InOverlapRotation.GetAndAdvance();
		const FVector3f OverlapExtent = InOverlapExtent.GetAndAdvance();

		// System scripts can run in Niagara's concurrent tick, where the world must not be searched and components
		// must not be read: the box is kept for this tick's post simulate tick
		if (InstanceIndex == 0)
		{
			InstanceData->bFindBodiesRequested = true;
			InstanceData->FindBodiesOrigin = LWCConverter.ConvertSimulationPositionToWorld(OverlapOrigin);
			InstanceData->FindBodiesRotation = FQuat(OverlapRotation);
			InstanceData->FindBodiesExtent = FVector(OverlapExtent);
		}

		OutNumBodies.SetAndAdvance(InstanceData->NumBodies);
	}
}

void UNiagaraDataInterfaceFluidBodyForces::VMGetBodiesBox(FVectorVMExternalFunctionContext& Context)
{
	using namespace NDIFluidBodyForcesLocal;

	VectorVM::FUserPtrHandler<FInstanceData_GameThread> InstanceData(Context);
	FNDIInputParam<FNiagaraPosition> InBoxOrigin(Context);
	FNDIInputParam<FQuat4f> InBoxRotation(Context);
	FNDIInputParam<FVector3f> InBoxExtent(Context);
	FNDIOutputParam<bool> OutValid(Context);
	FNDIOutputParam<FVector3f> OutMin(Context);
	FNDIOutputParam<FVector3f> OutMax(Context);

	// The slots' boxes are in the simulation space of the tick they were captured in, which is another one when the
	// system has changed its large world tile since
	const FVector3f TileShift = (InstanceData->SnapshotLWCTile - InstanceData->SystemInstance->GetLWCTile()) * float(FLargeWorldRenderScalar::GetTileSize());

	for (int32 InstanceIndex = 0; InstanceIndex < Context.GetNumInstances(); ++InstanceIndex)
	{
		const FVector3f BoxOrigin = InBoxOrigin.GetAndAdvance();
		const FQuat4f BoxRotation = InBoxRotation.GetAndAdvance();
		const FVector3f BoxExtent = InBoxExtent.GetAndAdvance();
		const FVector3f InvBoxExtent = FVector3f::OneVector / BoxExtent.ComponentMax(FVector3f(UE_SMALL_NUMBER));

		FBox3f Fractions(ForceInit);
		for (int32 SlotIndex = 0; SlotIndex < MaxSlots; ++SlotIndex)
		{
			if (InstanceData->SlotCenterRadius[SlotIndex].W < 0.f)
			{
				continue;
			}

			const FVector3f SlotBoxCenter = FVector3f(InstanceData->SlotBoxCenter[SlotIndex]) + TileShift;
			const FVector4f& Rotation = InstanceData->SlotBoxRotation[SlotIndex];
			const FQuat4f SlotBoxRotation(Rotation.X, Rotation.Y, Rotation.Z, Rotation.W);
			const FVector3f SlotBoxExtent(InstanceData->SlotBoxExtent[SlotIndex]);

			// The poses are the last tick's: this tick's are captured after the scripts ran, and those are the ones the
			// fluid gets. So the box is swept along the body's velocity over a tick and padded by what its spin can move
			// a corner; without that a fast body's leading faces lie outside the cells a stage is dispatched over.
			const float TickSeconds = InstanceData->LastTickSeconds;
			const FVector3f Travel = FVector3f(InstanceData->SlotLinearVelocity[SlotIndex]) * TickSeconds;
			const float SpinTravel = FVector3f(InstanceData->SlotAngularVelocity[SlotIndex]).Size() * TickSeconds * InstanceData->SlotCenterRadius[SlotIndex].W;

			FBox3f SlotFractions(ForceInit);
			for (int32 Corner = 0; Corner < 8; ++Corner)
			{
				const FVector3f Signs((Corner & 1) ? 1.f : -1.f, (Corner & 2) ? 1.f : -1.f, (Corner & 4) ? 1.f : -1.f);
				const FVector3f CornerPosition = SlotBoxCenter + SlotBoxRotation.RotateVector(SlotBoxExtent * Signs);
				SlotFractions += BoxRotation.UnrotateVector(CornerPosition - BoxOrigin) * InvBoxExtent + FVector3f(0.5f);
				SlotFractions += BoxRotation.UnrotateVector(CornerPosition + Travel - BoxOrigin) * InvBoxExtent + FVector3f(0.5f);
			}
			Fractions += SlotFractions.ExpandBy(SpinTravel * InvBoxExtent);
		}

		const bool bValid = Fractions.IsValid != 0;
		OutValid.SetAndAdvance(bValid);
		OutMin.SetAndAdvance(bValid ? Fractions.Min : FVector3f::ZeroVector);
		OutMax.SetAndAdvance(bValid ? Fractions.Max : FVector3f::ZeroVector);
	}
}

int32 UNiagaraDataInterfaceFluidBodyForces::PerInstanceDataSize() const
{
	return sizeof(NDIFluidBodyForcesLocal::FInstanceData_GameThread);
}

bool UNiagaraDataInterfaceFluidBodyForces::InitPerInstanceData(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance)
{
	using namespace NDIFluidBodyForcesLocal;

	FInstanceData_GameThread* InstanceData = new(PerInstanceData) FInstanceData_GameThread();
	InstanceData->SystemInstance = SystemInstance;
	InstanceData->World = SystemInstance->GetWorld();
	InstanceData->Settings = ResolveSettings(*SystemInstance);
	for (int32 SlotIndex = 0; SlotIndex < MaxSlots; ++SlotIndex)
	{
		InstanceData->SlotCenterRadius[SlotIndex] = FVector4f(0.f, 0.f, 0.f, -1.f);
		InstanceData->SlotBoxCenter[SlotIndex] = FVector4f(0.f, 0.f, 0.f, 0.f);
		InstanceData->SlotBoxRotation[SlotIndex] = FVector4f(0.f, 0.f, 0.f, 1.f);
		InstanceData->SlotBoxExtent[SlotIndex] = FVector4f(0.f, 0.f, 0.f, 0.f);
		InstanceData->SlotLinearVelocity[SlotIndex] = FVector4f(0.f, 0.f, 0.f, 0.f);
		InstanceData->SlotAngularVelocity[SlotIndex] = FVector4f(0.f, 0.f, 0.f, 0.f);
	}

	return true;
}

void UNiagaraDataInterfaceFluidBodyForces::DestroyPerInstanceData(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance)
{
	using namespace NDIFluidBodyForcesLocal;

	FInstanceData_GameThread* InstanceData = static_cast<FInstanceData_GameThread*>(PerInstanceData);
	InstanceData->~FInstanceData_GameThread();

	FNDIProxy* Proxy_GT = GetProxyAs<FNDIProxy>();

	ENQUEUE_RENDER_COMMAND(FNDIFluidBodyForces_RemoveInstance)
	(
		[Proxy_RT=Proxy_GT, InstanceID_RT=SystemInstance->GetId()](FRHICommandListImmediate& RHICmdList)
		{
			Proxy_RT->PerInstanceData_RenderThread.Remove(InstanceID_RT);
		}
	);
}

bool UNiagaraDataInterfaceFluidBodyForces::PerInstanceTickPostSimulate(void* PerInstanceData, FNiagaraSystemInstance* SystemInstance, float DeltaSeconds)
{
	using namespace NDIFluidBodyForcesLocal;

	FInstanceData_GameThread* InstanceData = static_cast<FInstanceData_GameThread*>(PerInstanceData);
	const FNiagaraLWCConverter LWCConverter = SystemInstance->GetLWCConverter();
	InstanceData->Settings = ResolveSettings(*SystemInstance);
	InstanceData->LastTickSeconds = DeltaSeconds;
	InstanceData->SnapshotLWCTile = SystemInstance->GetLWCTile();

	UWorld* World = InstanceData->World.Get();
	if (InstanceData->bFindBodiesRequested)
	{
		InstanceData->bFindBodiesRequested = false;
		if (World != nullptr)
		{
			FindBodies(*InstanceData, *World, InstanceData->Settings.ObjectChannel, InstanceData->FindBodiesOrigin, InstanceData->FindBodiesRotation, InstanceData->FindBodiesExtent);
		}
	}
	UBuoyancySubsystem* BuoyancySubsystem = World != nullptr ? World->GetSubsystem<UBuoyancySubsystem>() : nullptr;
	if (BuoyancySubsystem != nullptr)
	{
		InstanceData->ForceQueue = BuoyancySubsystem->GetOrCreateFluidForceQueue();
	}
	else
	{
		InstanceData->ForceQueue.Reset();
	}
	InstanceData->GravityMagnitude = World != nullptr ? FMath::Abs(World->GetGravityZ()) : 0.0;

	InstanceData->NumSlots = 0;
	InstanceData->NumBodies = 0;
	InstanceData->FrameNumber = GFrameCounter;
	InstanceData->GameTimeSeconds = World != nullptr ? World->GetTimeSeconds() : 0.0;
	for (int32 SlotIndex = 0; SlotIndex < MaxSlots; ++SlotIndex)
	{
		FSlot& Slot = InstanceData->Slots[SlotIndex];
		FSlotBody& SlotBody = InstanceData->SlotBodies[SlotIndex];
		SlotBody = FSlotBody();

		UPrimitiveComponent* Component = Slot.Component.Get();
		InstanceData->NumBodies += Component != nullptr ? 1 : 0;
		const FBodyInstance* BodyInstance = Component != nullptr ? Component->GetBodyInstance() : nullptr;
		if (BodyInstance == nullptr || !BodyInstance->IsInstanceSimulatingPhysics())
		{
			InstanceData->SlotCenterRadius[SlotIndex] = FVector4f(0.f, 0.f, 0.f, -1.f);
			continue;
		}

		const FVector Scale = Component->GetComponentScale();
		const UBodySetup* BodySetup = BodyInstance->GetBodySetup();
		if (Slot.CachedComponent != Component || Slot.CachedBodySetup != BodySetup || Slot.CachedScale != Scale)
		{
			const AActor* Owner = Component->GetOwner();
			Slot.CachedComponent = Component;
			Slot.CachedBodySetup = BodySetup;
			Slot.CachedScale = Scale;
			Slot.DebugName = Owner != nullptr ? Owner->GetFName() : Component->GetFName();
			Slot.BodyVolume = BodySetup != nullptr ? BodySetup->GetScaledVolume(Scale) : 0.0;
		}

		const FVector WorldCenterOfMass = BodyInstance->GetCOMPosition();
		const FQuat WorldRotation = BodyInstance->GetUnrealWorldTransform().GetRotation();

		if (Chaos::FSingleParticlePhysicsProxy* PhysicsProxy = BodyInstance->GetPhysicsActor())
		{
			SlotBody.Proxy = PhysicsProxy;
			SlotBody.UniqueIdx = PhysicsProxy->GetGameThreadAPI().UniqueIdx();
			SlotBody.SyncTimestamp = PhysicsProxy->GetSyncTimestamp();
		}
		SlotBody.DebugName = Slot.DebugName;
		SlotBody.BodyVolume = Slot.BodyVolume;
		SlotBody.CenterOfMass = WorldCenterOfMass;
		SlotBody.Rotation = WorldRotation;

		// The fins travel with the body as the fluid saw it, about its center of mass, so the apply puts the lift where
		// the fin is after the rider has moved the center of mass
		if (const AActor* FinOwner = Component->GetOwner())
		{
			TInlineComponentArray<UBuoyancyFinComponent*> FinComponents(FinOwner);
			for (const UBuoyancyFinComponent* Fin : FinComponents)
			{
				// The fin's numbers are taken from its settings as they are now, so a rake or a depth set at runtime
				// pushes as set whether or not the mesh was rebuilt. A scale on the component moves the force point and
				// leaves the area and the coefficients as set.
				const float FinArea = Fin != nullptr ? Fin->GetArea() : 0.f;
				if (Fin == nullptr || !Fin->bEnabled || FinArea <= 0.f || !Fin->IsAttachedTo(Component))
				{
					continue;
				}
				const FTransform& FinTransform = Fin->GetComponentTransform();
				const FQuat FinRotation = FinTransform.GetRotation() * Fin->GetFinRotation();
				FBuoyancyFinSpec& Spec = SlotBody.Fins.AddDefaulted_GetRef();
				Spec.Position = WorldRotation.UnrotateVector(FinTransform.TransformPosition(Fin->GetForcePointLocal()) - WorldCenterOfMass);
				Spec.Chord = WorldRotation.UnrotateVector(FinRotation.GetAxisX());
				Spec.Normal = WorldRotation.UnrotateVector(FinRotation.GetAxisY());
				Spec.Area = FinArea;
				Spec.LiftSlope = Fin->GetLiftSlope();
				Spec.StallAngle = FMath::DegreesToRadians(UBuoyancyFinComponent::StallAngleDegrees);
				Spec.ZeroLiftAngle = Fin->GetZeroLiftAngle();
				Spec.ProfileDrag = UBuoyancyFinComponent::ProfileDragCoefficient;
				Spec.InducedDragFactor = Fin->GetInducedDragFactor();
				Spec.PlateNormalForce = Fin->GetPlateNormalForce();
			}
		}

		// The body's box is the component's own bounds: a collision shape or a welded child that reaches outside them
		// gets no force there
		const FBoxSphereBounds LocalBounds = Component->GetLocalBounds();
		const FNiagaraPosition CenterOfMass = LWCConverter.ConvertWorldToSimulationPosition(WorldCenterOfMass);
		const FTransform& ComponentTransform = Component->GetComponentTransform();
		// The sphere the fluid gathers the body's cells in is centered on the center of mass: it has to hold the whole
		// box wherever a rider or a ballast puts the center of mass, or the far end of the body gets no force
		const FVector WorldBoxCenter = ComponentTransform.TransformPosition(LocalBounds.Origin);
		const float Radius = float((LocalBounds.BoxExtent * Scale.GetAbs()).Size() + FVector::Dist(WorldBoxCenter, WorldCenterOfMass));
		InstanceData->SlotCenterRadius[SlotIndex] = FVector4f(CenterOfMass, Radius);

		const FQuat4f BoxRotation(ComponentTransform.GetRotation());
		InstanceData->SlotBoxCenter[SlotIndex] = FVector4f(LWCConverter.ConvertWorldToSimulationPosition(WorldBoxCenter), 0.f);
		InstanceData->SlotBoxRotation[SlotIndex] = FVector4f(BoxRotation.X, BoxRotation.Y, BoxRotation.Z, BoxRotation.W);
		InstanceData->SlotBoxExtent[SlotIndex] = FVector4f(FVector3f(LocalBounds.BoxExtent * Scale.GetAbs()), 0.f);
		InstanceData->SlotLinearVelocity[SlotIndex] = FVector4f(FVector3f(BodyInstance->GetUnrealWorldVelocity()), 0.f);
		InstanceData->SlotAngularVelocity[SlotIndex] = FVector4f(FVector3f(BodyInstance->GetUnrealWorldAngularVelocityInRadians()), 0.f);

		const FQuat4f MassRotation(BodyInstance->GetMassSpaceToWorldSpace().GetRotation());
		SlotBody.Mass = BodyInstance->GetBodyMass();
		SlotBody.Inertia = BodyInstance->GetBodyInertiaTensor();
		SlotBody.Velocity = BodyInstance->GetUnrealWorldVelocity();
		SlotBody.AngularVelocity = BodyInstance->GetUnrealWorldAngularVelocityInRadians();
		InstanceData->SlotMassInertia[SlotIndex] = FVector4f(FVector3f(SlotBody.Inertia * KgToG), float(SlotBody.Mass * KgToG));
		InstanceData->SlotMassRotation[SlotIndex] = FVector4f(MassRotation.X, MassRotation.Y, MassRotation.Z, MassRotation.W);
		// What the apply uses: the acceleration of the body's own Chaos gravity group, which the physics thread tells at
		// every step. The world's gravity stands in until its first step with this fluid.
		FVector GravityAcceleration(0.0, 0.0, World != nullptr ? World->GetGravityZ() : 0.0);
		FVector ExternalAcceleration = FVector::ZeroVector;
		// what the physics thread measured on the body beyond the fluid and gravity (the reaction of the contacts that
		// hold it, thrust, other forces), how far behind this frame the result it is applying is, and what the body
		// gained from outside since the previous tick, so the solve starts from the velocity the body is about to have
		// plus that gain
		int32 ResultLagFrames = 0;
		FVector VelocityGain = FVector::ZeroVector;
		FVector AngularVelocityGain = FVector::ZeroVector;
		if (const TSharedPtr<FBuoyancyFluidForceQueue> ForceQueue = InstanceData->ForceQueue.Pin())
		{
			if (SlotBody.Proxy != nullptr)
			{
				ForceQueue->GetGravityAcceleration(SlotBody.Proxy->GetGameThreadAPI().GravityGroupIndex(), GravityAcceleration);
			}
			FBuoyancyFluidForceQueue::FBodyFeedback Feedback;
			if (SlotBody.Proxy != nullptr && ForceQueue->GetBodyFeedback(SlotBody.Proxy, SlotBody.SyncTimestamp, Feedback))
			{
				// A feedback the physics thread has not renewed for a while (a hitch, a pause) says nothing current about
				// the body's acceleration or the lag. Its sums are still the last word on what the body has gained, so
				// the baseline below is taken from them either way: a result that traveled without one would have the
				// apply carry every gain since the body entered the fluid.
				const bool bCurrent = FPlatformTime::Seconds() - Feedback.Seconds < FeedbackMaxAgeSeconds;
				if (bCurrent)
				{
					ExternalAcceleration += Feedback.ExternalAcceleration;
					if (Feedback.AppliedFluidFrame > 0 && Feedback.AppliedFluidFrame < GFrameCounter)
					{
						ResultLagFrames = int32(FMath::Min<uint64>(GFrameCounter - Feedback.AppliedFluidFrame, 5));
					}
				}
				FGainMemory& Memory = InstanceData->GainMemory.FindOrAdd(SlotBody.Proxy);
				const bool bSameSums = Memory.Frame > 0 && Memory.Generation == Feedback.ExternalGeneration && Memory.SyncTimestamp == SlotBody.SyncTimestamp;
				if (bSameSums)
				{
					VelocityGain = Feedback.CumulativeExternalVelocity - Memory.CumulativeVelocity;
					AngularVelocityGain = Feedback.CumulativeExternalAngularVelocity - Memory.CumulativeAngularVelocity;
				}
				if (!bCurrent || !bSameSums || Feedback.bInContact || VelocityGain.SizeSquared() > FMath::Square(MaxTrialVelocityGain) || AngularVelocityGain.SizeSquared() > FMath::Square(MaxTrialAngularVelocityGain))
				{
					// The sums restarted (the apply was interrupted, or this is the first time they are read), or the body
					// took a jump or a hit beyond what the solve lets the boundary change in one step, or a contact holds
					// it. The captured velocity already holds everything the body gained, and for a held body it is the
					// velocity Chaos made respect the contact, so the solve starts there, as with no result in flight.
					VelocityGain = FVector::ZeroVector;
					AngularVelocityGain = FVector::ZeroVector;
					ResultLagFrames = 0;
				}
				// Everything the body gained up to here is in this tick's solve one way or the other; the result takes
				// the sums along so the apply can carry what the body gains after them
				SlotBody.bHasExternalBaseline = true;
				SlotBody.ExternalVelocityBaseline = Feedback.CumulativeCarriedVelocity;
				SlotBody.ExternalAngularVelocityBaseline = Feedback.CumulativeExternalAngularVelocity;
				SlotBody.ExternalBaselineGeneration = Feedback.ExternalGeneration;
				Memory.CumulativeVelocity = Feedback.CumulativeExternalVelocity;
				Memory.CumulativeAngularVelocity = Feedback.CumulativeExternalAngularVelocity;
				Memory.Generation = Feedback.ExternalGeneration;
				Memory.Frame = GFrameCounter;
				Memory.SyncTimestamp = SlotBody.SyncTimestamp;
			}
		}
		if (BodyInstance->bEnableGravity)
		{
			ExternalAcceleration += GravityAcceleration;
		}
		InstanceData->SlotExternalAcceleration[SlotIndex] = FVector4f(FVector3f(ExternalAcceleration), float(ResultLagFrames));
		InstanceData->SlotVelocityGain[SlotIndex] = FVector4f(FVector3f(VelocityGain), 0.f);
		InstanceData->SlotAngularVelocityGain[SlotIndex] = FVector4f(FVector3f(AngularVelocityGain), 0.f);
		InstanceData->NumSlots = SlotIndex + 1;
	}
	for (auto It = InstanceData->GainMemory.CreateIterator(); It; ++It)
	{
		if (It.Value().Frame + 120 < GFrameCounter)
		{
			It.RemoveCurrent();
		}
	}
	return false;
}

void UNiagaraDataInterfaceFluidBodyForces::ProvidePerInstanceDataForRenderThread(void* DataForRenderThread, void* PerInstanceData, const FNiagaraSystemInstanceID& SystemInstance)
{
	using namespace NDIFluidBodyForcesLocal;

	const FInstanceData_GameThread* InstanceData = static_cast<const FInstanceData_GameThread*>(PerInstanceData);
	FGameToRenderData* GameToRenderData = new(DataForRenderThread) FGameToRenderData();
	GameToRenderData->NumSlots = InstanceData->NumSlots;
	GameToRenderData->FrameNumber = InstanceData->FrameNumber;
	GameToRenderData->GameTimeSeconds = InstanceData->GameTimeSeconds;
	for (int32 SlotIndex = 0; SlotIndex < MaxSlots; ++SlotIndex)
	{
		GameToRenderData->SlotCenterRadius[SlotIndex] = InstanceData->SlotCenterRadius[SlotIndex];
		GameToRenderData->SlotBoxCenter[SlotIndex] = InstanceData->SlotBoxCenter[SlotIndex];
		GameToRenderData->SlotBoxRotation[SlotIndex] = InstanceData->SlotBoxRotation[SlotIndex];
		GameToRenderData->SlotBoxExtent[SlotIndex] = InstanceData->SlotBoxExtent[SlotIndex];
		GameToRenderData->SlotLinearVelocity[SlotIndex] = InstanceData->SlotLinearVelocity[SlotIndex];
		GameToRenderData->SlotAngularVelocity[SlotIndex] = InstanceData->SlotAngularVelocity[SlotIndex];
		GameToRenderData->SlotMassInertia[SlotIndex] = InstanceData->SlotMassInertia[SlotIndex];
		GameToRenderData->SlotMassRotation[SlotIndex] = InstanceData->SlotMassRotation[SlotIndex];
		GameToRenderData->SlotExternalAcceleration[SlotIndex] = InstanceData->SlotExternalAcceleration[SlotIndex];
		GameToRenderData->SlotVelocityGain[SlotIndex] = InstanceData->SlotVelocityGain[SlotIndex];
		GameToRenderData->SlotAngularVelocityGain[SlotIndex] = InstanceData->SlotAngularVelocityGain[SlotIndex];
	}
	for (int32 SlotIndex = 0; SlotIndex < InstanceData->NumSlots; ++SlotIndex)
	{
		GameToRenderData->SlotBodies[SlotIndex] = InstanceData->SlotBodies[SlotIndex];
	}

	GameToRenderData->SourceId = SystemInstance;
	GameToRenderData->ForceQueue = InstanceData->ForceQueue;
	GameToRenderData->GravityMagnitude = InstanceData->GravityMagnitude;
	GameToRenderData->Settings = InstanceData->Settings;
}

FBuoyancyFluidForceSettings UNiagaraDataInterfaceFluidBodyForces::ResolveSettings(const FNiagaraSystemInstance& SystemInstance) const
{
	if (const USceneComponent* AttachComponent = SystemInstance.GetAttachComponent())
	{
		if (const AActor* Owner = AttachComponent->GetOwner())
		{
			// An actor may run several fluids: take the provider that claims this component, else the first one
			const IBuoyancyFluidForceSettingsProvider* FirstProvider = nullptr;
			for (UActorComponent* Component : Owner->GetComponents())
			{
				if (const IBuoyancyFluidForceSettingsProvider* Provider = Cast<IBuoyancyFluidForceSettingsProvider>(Component))
				{
					if (Provider->ProvidesFluidForceSettingsFor(AttachComponent))
					{
						return Provider->GetFluidForceSettings();
					}
					if (FirstProvider == nullptr)
					{
						FirstProvider = Provider;
					}
				}
			}
			if (FirstProvider != nullptr)
			{
				return FirstProvider->GetFluidForceSettings();
			}
		}
	}

	FBuoyancyFluidForceSettings Settings;
	Settings.ObjectChannel = ObjectChannel;
	Settings.bApplyForces = bApplyForces;
	Settings.ForcePrecision = ForcePrecision;
	Settings.TorquePrecision = TorquePrecision;
	// The fallback has one stabilization rate for both velocities
	Settings.LinearDamping = WaterDrag;
	Settings.AngularDamping = WaterDrag;
	return Settings;
}

bool UNiagaraDataInterfaceFluidBodyForces::Equals(const UNiagaraDataInterface* Other) const
{
	if (!Super::Equals(Other))
	{
		return false;
	}

	const UNiagaraDataInterfaceFluidBodyForces* OtherTyped = CastChecked<const UNiagaraDataInterfaceFluidBodyForces>(Other);
	return
		OtherTyped->ObjectChannel == ObjectChannel &&
		OtherTyped->bApplyForces == bApplyForces &&
		OtherTyped->ForcePrecision == ForcePrecision &&
		OtherTyped->TorquePrecision == TorquePrecision &&
		OtherTyped->WaterDrag == WaterDrag;
}

bool UNiagaraDataInterfaceFluidBodyForces::CopyToInternal(UNiagaraDataInterface* Destination) const
{
	if (!Super::CopyToInternal(Destination))
	{
		return false;
	}

	UNiagaraDataInterfaceFluidBodyForces* DestinationTyped = CastChecked<UNiagaraDataInterfaceFluidBodyForces>(Destination);
	DestinationTyped->ObjectChannel = ObjectChannel;
	DestinationTyped->bApplyForces = bApplyForces;
	DestinationTyped->ForcePrecision = ForcePrecision;
	DestinationTyped->TorquePrecision = TorquePrecision;
	DestinationTyped->WaterDrag = WaterDrag;
	return true;
}

#if WITH_EDITORONLY_DATA
bool UNiagaraDataInterfaceFluidBodyForces::AppendCompileHash(FNiagaraCompileHashVisitor* InVisitor) const
{
	if (!Super::AppendCompileHash(InVisitor))
	{
		return false;
	}

	InVisitor->UpdateShaderFile(NDIFluidBodyForcesLocal::TemplateShaderFilePath);
	InVisitor->UpdateShaderParameters<NDIFluidBodyForcesLocal::FShaderParameters>();
	return true;
}

void UNiagaraDataInterfaceFluidBodyForces::GetParameterDefinitionHLSL(const FNiagaraDataInterfaceGPUParamInfo& ParamInfo, FString& OutHLSL)
{
	const TMap<FString, FStringFormatArg> TemplateArgs =
	{
		{TEXT("ParameterName"), ParamInfo.DataInterfaceHLSLSymbol},
	};
	AppendTemplateHLSL(OutHLSL, NDIFluidBodyForcesLocal::TemplateShaderFilePath, TemplateArgs);
}

bool UNiagaraDataInterfaceFluidBodyForces::GetFunctionHLSL(const FNiagaraDataInterfaceGPUParamInfo& ParamInfo, const FNiagaraDataInterfaceGeneratedFunction& FunctionInfo, int FunctionInstanceIndex, FString& OutHLSL)
{
	using namespace NDIFluidBodyForcesLocal;

	return
		FunctionInfo.DefinitionName == NAME_GetNumSlots ||
		FunctionInfo.DefinitionName == NAME_GetSlotBounds ||
		FunctionInfo.DefinitionName == NAME_AccumulateSlotForce ||
		FunctionInfo.DefinitionName == NAME_AccumulateSlotWetCell ||
		FunctionInfo.DefinitionName == NAME_AccumulateSlotWaterline ||
		FunctionInfo.DefinitionName == NAME_AccumulateSlotDryCell ||
		FunctionInfo.DefinitionName == NAME_AccumulateTick ||
		FunctionInfo.DefinitionName == NAME_GetFarFieldBand ||
		FunctionInfo.DefinitionName == NAME_GetSlotBoxDistance ||
		FunctionInfo.DefinitionName == NAME_AccumulateSlotFarFieldCell ||
		FunctionInfo.DefinitionName == NAME_AccumulateSlotFarFieldSurface ||
		FunctionInfo.DefinitionName == NAME_AccumulateSlotSkinFriction ||
		FunctionInfo.DefinitionName == NAME_GetSlotPose ||
		FunctionInfo.DefinitionName == NAME_GetSlotVelocity ||
		FunctionInfo.DefinitionName == NAME_GetSlotMassProperties ||
		FunctionInfo.DefinitionName == NAME_GetSlotStiffness ||
		FunctionInfo.DefinitionName == NAME_GetSlotResultLag ||
		FunctionInfo.DefinitionName == NAME_GetDampingRatios ||
		FunctionInfo.DefinitionName == NAME_GetSlotSurfaceMotion ||
		FunctionInfo.DefinitionName == NAME_GetSlotVelocityGain ||
		FunctionInfo.DefinitionName == NAME_AccumulateSlotDeltaVelocity ||
		FunctionInfo.DefinitionName == NAME_AccumulateSlotConvergence;
}
#endif

void UNiagaraDataInterfaceFluidBodyForces::BuildShaderParameters(FNiagaraShaderParametersBuilder& ShaderParametersBuilder) const
{
	ShaderParametersBuilder.AddNestedStruct<NDIFluidBodyForcesLocal::FShaderParameters>();
}

void UNiagaraDataInterfaceFluidBodyForces::SetShaderParameters(const FNiagaraDataInterfaceSetShaderParametersContext& Context) const
{
	using namespace NDIFluidBodyForcesLocal;

	FNDIProxy& DIProxy = Context.GetProxy<FNDIProxy>();
	FInstanceData_RenderThread& InstanceData = DIProxy.PerInstanceData_RenderThread.FindOrAdd(Context.GetSystemInstanceID());
	if (InstanceData.RDGTransientBufferUAV == nullptr)
	{
		DIProxy.PrepareForceBuffer(Context.GetGraphBuilder(), InstanceData, InstanceData.bClearBeforeNextTick);
		InstanceData.bClearBeforeNextTick = false;
	}

	FShaderParameters* ShaderParameters = Context.GetParameterNestedStruct<FShaderParameters>();
	ShaderParameters->NumSlots = InstanceData.SlotTable.NumSlots;
	ShaderParameters->ForcePrecision = InstanceData.SlotTable.Settings.ForcePrecision;
	ShaderParameters->TorquePrecision = InstanceData.SlotTable.Settings.TorquePrecision;
	ShaderParameters->FarFieldBandMinCells = InstanceData.SlotTable.Settings.FarFieldBandMinCells;
	// a band at least a cell wide, whatever order the two settings are in
	ShaderParameters->FarFieldBandMaxCells = FMath::Max(InstanceData.SlotTable.Settings.FarFieldBandMaxCells, InstanceData.SlotTable.Settings.FarFieldBandMinCells + 1.f);
	const FBuoyancyFluidForceSettings& Settings = InstanceData.SlotTable.Settings;
	ShaderParameters->SkinFrictionScale = Settings.bEnableSkinFriction ? Settings.SkinFrictionFormFactor : 0.f;
	ShaderParameters->KinematicViscosity = FMath::Max(Settings.KinematicViscosity, UE_KINDA_SMALL_NUMBER);
	ShaderParameters->HeaveDampingRatio = FMath::Max(Settings.HeaveDampingRatio, 0.f);
	ShaderParameters->TiltDampingRatio = FMath::Max(Settings.TiltDampingRatio, 0.f);
	const FSlotFeedbackCache* FeedbackCache = InstanceData.FeedbackCache.Get();
	for (int32 SlotIndex = 0; SlotIndex < MaxSlots; ++SlotIndex)
	{
		ShaderParameters->SlotCenterRadius[SlotIndex] = InstanceData.SlotTable.SlotCenterRadius[SlotIndex];
		ShaderParameters->SlotBoxCenter[SlotIndex] = InstanceData.SlotTable.SlotBoxCenter[SlotIndex];
		ShaderParameters->SlotBoxRotation[SlotIndex] = InstanceData.SlotTable.SlotBoxRotation[SlotIndex];
		ShaderParameters->SlotBoxExtent[SlotIndex] = InstanceData.SlotTable.SlotBoxExtent[SlotIndex];
		ShaderParameters->SlotLinearVelocity[SlotIndex] = InstanceData.SlotTable.SlotLinearVelocity[SlotIndex];
		ShaderParameters->SlotAngularVelocity[SlotIndex] = InstanceData.SlotTable.SlotAngularVelocity[SlotIndex];
		ShaderParameters->SlotMassInertia[SlotIndex] = InstanceData.SlotTable.SlotMassInertia[SlotIndex];
		ShaderParameters->SlotMassRotation[SlotIndex] = InstanceData.SlotTable.SlotMassRotation[SlotIndex];
		ShaderParameters->SlotExternalAcceleration[SlotIndex] = InstanceData.SlotTable.SlotExternalAcceleration[SlotIndex];
		ShaderParameters->SlotVelocityGain[SlotIndex] = InstanceData.SlotTable.SlotVelocityGain[SlotIndex];
		ShaderParameters->SlotAngularVelocityGain[SlotIndex] = InstanceData.SlotTable.SlotAngularVelocityGain[SlotIndex];
		const FSlotBody& SlotBody = InstanceData.SlotTable.SlotBodies[SlotIndex];
		const bool bSlotSummed = InstanceData.SummedBodies[SlotIndex].IsBody(SlotBody);
		ShaderParameters->SlotSurfaceSumShift[SlotIndex] = bSlotSummed ? FVector4f(FVector3f(SlotBody.CenterOfMass - InstanceData.SurfaceSumOrigins[SlotIndex]), 0.f) : FVector4f(0.f, 0.f, 0.f, 0.f);
		const bool bSlotFeedback = FeedbackCache != nullptr && FeedbackCache->SlotOccupants[SlotIndex].IsBody(SlotBody);
		ShaderParameters->SlotAddedMass[SlotIndex] = bSlotFeedback ? FeedbackCache->SlotAddedMass[SlotIndex] : FVector4f(0.f, 0.f, 0.f, 0.f);
		ShaderParameters->SlotAddedInertia[SlotIndex] = bSlotFeedback ? FeedbackCache->SlotAddedInertia[SlotIndex] : FVector4f(0.f, 0.f, 0.f, 0.f);
		ShaderParameters->SlotFarFieldVelocity[SlotIndex] = bSlotFeedback ? FeedbackCache->SlotFarFieldVelocity[SlotIndex] : FVector4f(0.f, 0.f, 0.f, 0.f);
		ShaderParameters->SlotStiffness[SlotIndex] = bSlotFeedback ? FeedbackCache->SlotStiffness[SlotIndex] : FVector4f(0.f, 0.f, 0.f, 0.f);
		ShaderParameters->SlotSurfaceVelocity[SlotIndex] = FVector4f(0.f, 0.f, bSlotFeedback ? FeedbackCache->SlotSurfaceVelocity[SlotIndex] : 0.f, 0.f);
		ShaderParameters->SlotSurfaceAngularVelocity[SlotIndex] = bSlotFeedback ? FVector4f(FeedbackCache->SlotSurfaceAngularVelocity[SlotIndex], 0.f) : FVector4f(0.f, 0.f, 0.f, 0.f);
	}
	ShaderParameters->ForceBuffer = InstanceData.RDGTransientBufferUAV;
}

#undef LOCTEXT_NAMESPACE
