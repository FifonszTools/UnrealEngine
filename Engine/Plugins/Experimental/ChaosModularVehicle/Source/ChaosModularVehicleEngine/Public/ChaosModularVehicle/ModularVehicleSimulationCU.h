// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ChaosModularVehicle/ChaosSimModuleManagerAsyncCallback.h"
#include "Delegates/Delegate.h"
#include "SimModule/SimModuleTree.h"
#include "SimModule/SimModulesInclude.h"
#include "ModularVehicleBuilder.h"
#include "Chaos/CollisionFilterData.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/ParticleHandleFwd.h"
#include "CollisionQueryParams.h"
#include "Engine/EngineTypes.h"
#include "Chaos/PhysicsObject.h"
#include "Chaos/PhysicsObjectInterface.h"
#include "Containers/ArrayView.h"
#include "Misc/ScopeRWLock.h"
#include "Misc/TransactionallySafeRWLock.h"

#define UE_API CHAOSMODULARVEHICLEENGINE_API

DECLARE_LOG_CATEGORY_EXTERN(LogModularVehicleSim, Log, All);

struct FModularVehicleAsyncInput;
struct FChaosSimModuleManagerAsyncOutput;
struct FModuleInputContainer;

struct FModularVehicleDebugParams
{
	bool ShowDebug = false;
	bool SuspensionRaycastsEnabled = true;
	bool ShowSuspensionRaycasts = false;
	bool ShowWheelData = false;
	bool ShowRaycastMaterial = false;
	bool ShowWheelCollisionNormal = false;

	bool DisableAnim = false;
	float FrictionOverride = 1.0f;
};

namespace Chaos
{
	class FClusterUnionPhysicsProxy;
	class FPBDRigidsSolver;
	class FSingleParticlePhysicsProxy;
}

/** Cached result of a single suspension raycast, reused during resimulation.
 *  During resim the vehicle position differs from the original frame, so we
 *  cache the ground-plane data (hit point, normal, surface properties) and
 *  recompute the spring length each resim frame via ray-plane intersection.
 *  The ground body and hit object are cached with the plane and restored with it. */
struct FCachedSuspensionRaycast
{
	bool bHasHit = false;
	float WheelRadius = 0.f;

	/** Raw ground hit position in world space (before wheel-radius offset). */
	FVector GroundHitPosition = FVector::ZeroVector;
	/** Ground surface normal at hit point. */
	FVector GroundHitNormal = FVector::ZeroVector;

	TEnumAsByte<EPhysicalSurface> SurfaceType = EPhysicalSurface::SurfaceType_Default;
	float SurfaceFriction = 1.f;

	/** The live hit called SetGroundInteraction; GroundParticle is what it passed (null for a static body). */
	bool bHasGroundInteraction = false;
	Chaos::FPBDRigidParticleHandle* GroundParticle = nullptr;
	/** The hit object the live path gave FSuspensionTargetPoint. */
	IPhysicsProxyBase* HitProxy = nullptr;

	/** Trace endpoints of the live frame and the spring offset its trace gave. A resim frame with bit-identical
	 *  endpoints replays this offset, because the plane intersection rounds differently from the trace. */
	FVector TraceStart = FVector::ZeroVector;
	FVector TraceEnd = FVector::ZeroVector;
	float SpringOffset = 0.f;
};

namespace ModularVehicleSuspension
{
	/** An enabled raycast suspension and the data its raycast needs this step. */
	struct FRaycastSuspension
	{
		int32 NodeIdx = INDEX_NONE;
		Chaos::FSuspensionBaseInterface* Suspension = nullptr;
		Chaos::FWheelBaseInterface* Wheel = nullptr;
		/** WheelRadius and Trace are only filled on the trace path, by ComputeSuspensionTraces. */
		float WheelRadius = 0.f;
		Chaos::FSpringTrace Trace;
	};
	using FRaycastSuspensions = TArray<FRaycastSuspension, TInlineAllocator<8>>;
	using FWheels = TArray<Chaos::FWheelBaseInterface*, TInlineAllocator<8>>;
}

namespace ChaosInterface
{
	struct FPTRaycastHit;
}

class FModularVehicleSimulation;
DECLARE_MULTICAST_DELEGATE_EightParams(FModularVehicleSimulationCallback, FModularVehicleSimulation*, UWorld*, float, const FModularVehicleAsyncInput&, Chaos::FAllInputs&, IPhysicsProxyBase*, Chaos::FPBDRigidParticleHandle*, Chaos::FSimModuleTree*);
DECLARE_MULTICAST_DELEGATE_ThreeParams(FModularVehiclePreInputRecordCallback, FModularVehicleSimulation*, FInputInterface&, IPhysicsProxyBase*);
/**
 * Refines one suspension raycast. Called on the physics thread right after the line trace against the candidate bodies
 * and before the hit is used, with the hit so far; returns whether InOutHit holds a hit afterwards.
 */
DECLARE_DELEGATE_RetVal_SevenParams(bool, FModularVehicleSuspensionRaycastRefineCallback, Chaos::FReadPhysicsObjectInterface_Internal& /*Interface*/, TArrayView<const Chaos::FConstPhysicsObjectHandle> /*Candidates*/, const FVector& /*TraceStart*/, const FVector& /*TraceEnd*/, bool /*bTraceComplex*/, bool /*bHit*/, ChaosInterface::FPTRaycastHit& /*InOutHit*/);
DECLARE_DELEGATE_SixParams(FModularVehiclePostSolveCallback, FModularVehicleSimulation*, float, Chaos::FAllInputs&, IPhysicsProxyBase*, Chaos::FPBDRigidParticleHandle*, Chaos::FSimModuleTree*);
DECLARE_DELEGATE_FourParams(FModularVehicleContactModificationCallback, FModularVehicleSimulation*, Chaos::FCollisionContactModifier&, IPhysicsProxyBase*, Chaos::FSimModuleTree*);
/**
 * Fills the enabled wheels and the enabled raycast suspensions, each with its node index and wheel, from data the caller
 * already holds, in place of the module tree walk. Returns false, with both arrays left empty, to fall back to the walk.
 */
DECLARE_DELEGATE_RetVal_FourParams(bool, FModularVehicleGatherRaycastSuspensionsCallback, const FModularVehicleSimulation& /*Simulation*/, Chaos::FPBDRigidParticleHandle* /*RootParticle*/, ModularVehicleSuspension::FWheels& /*OutWheels*/, ModularVehicleSuspension::FRaycastSuspensions& /*OutSuspensions*/);

class FModularVehicleSimulation
{
public:
	using FInputNameMap = FInputInterface::FInputNameMap;

	FModularVehicleSimulation(bool InUsingNetworkPhysicsPrediction, int8 InNetMode)
		: bUsingNetworkPhysicsPrediction(InUsingNetworkPhysicsPrediction)
		, NetMode(InNetMode)
	{
	}

	virtual ~FModularVehicleSimulation()
	{
		Terminate();
		DeleteReusableOutputData();
	}

	UE_API void Initialize(TUniquePtr<Chaos::FSimModuleTree>& InSimModuleTree);
	UE_API void Terminate();

	void SetInputQuantizationType(EModuleInputQuantizationType InInputQuantizationType)
	{ 
		UE::TWriteScopeLock InputConfigLock(InputConfigurationLock);
		InputQuantizationType = InInputQuantizationType; 
	}	

	void SetInputMappings(const FInputNameMap& InNameMap)
	{ 
		UE::TWriteScopeLock InputConfigLock(InputConfigurationLock);
		InputNameMap = InNameMap; 
	}

	void SetStateMappings(const FInputNameMap& InNameMap)
	{
		UE::TWriteScopeLock InputConfigLock(InputConfigurationLock);
		StateNameMap = InNameMap;
	}

	void SetTestInputBuffer(TArray<FModuleInputContainer>& InTestInputBuffer, bool bInIsLoopBuffer, int32 InTestInputBufferStartFrame)
	{
		UE::TWriteScopeLock InputConfigLock(InputConfigurationLock);
		bIsLoopingTestInputBuffer = bInIsLoopBuffer;
		TestInputBuffer = InTestInputBuffer;
		TestInputBufferStartFrame = InTestInputBufferStartFrame;
	}

	UE_API void AppendTreeUpdates(Chaos::FSimTreeUpdates* InNextTreeUpdatesInternal);
	UE_API void ActionTreeUpdates();
	UE_API void GenerateReplicationStructure(FNetworkModularVehicleStates& State);

	/** Update called from Physics Thread */
	UE_API virtual void Simulate(UWorld* InWorld, float DeltaSeconds, const FModularVehicleAsyncInput& InputData, FModularVehicleAsyncOutput& OutputData, IPhysicsProxyBase* Proxy, Chaos::FPBDRigidParticleHandle* InRigidHandle);
	UE_API virtual void SimulateModuleTree(UWorld* InWorld, float DeltaSeconds, const FModularVehicleAsyncInput& InputData, FModularVehicleAsyncOutput& OutputData, IPhysicsProxyBase* Proxy, Chaos::FPBDRigidParticleHandle* InRigidHandle);

	UE_API virtual void OnContactModification(Chaos::FCollisionContactModifier& Modifier, IPhysicsProxyBase* Proxy);
	UE_API virtual void PostSolve(UWorld* InWorld, float DeltaSeconds, IPhysicsProxyBase* Proxy, Chaos::FPBDRigidParticleHandle* InRigidHandle);

	UE_API void ApplyDeferredForces(IPhysicsProxyBase* Proxy);

	UE_API void PerformAdditionalSimWork(float DeltaSeconds, UWorld* InWorld, const FModularVehicleAsyncInput& InputData, IPhysicsProxyBase* Proxy, Chaos::FAllInputs& AllInputs);

	UE_API void FillOutputState(FModularVehicleAsyncOutput& Output);

	/** Keep an output that this vehicle filled on an earlier step, so the next step can refill it. Physics thread only. */
	UE_API void SetReusableOutput(TUniquePtr<FModularVehicleAsyncOutput>&& InOutput);

	/** Return the output kept by SetReusableOutput with its data removed, or null. Physics thread only. */
	TUniquePtr<FModularVehicleAsyncOutput> TakeReusableOutput()
	{
		return MoveTemp(ReusableOutput);
	}

	const TUniquePtr<Chaos::FSimModuleTree>& GetSimComponentTree() const {
		Chaos::EnsureIsInPhysicsThreadContext();
		return SimModuleTree;
		}

	TUniquePtr<Chaos::FSimModuleTree>& AccessSimComponentTree() {
		return SimModuleTree; 
		}

	/** Changes whenever the module tree is replaced or tree updates are actioned. Lets callers cache module lookups between steps. */
	uint32 GetSimTreeRevision() const
	{
		return SimTreeRevision;
	}

	/** Whether this step fills the output state the game thread reads, given p.ModularVehicle.ResimOutputMode. */
	UE_API static bool ShouldFillOutputState(const Chaos::FPBDRigidsSolver& Solver);

	TUniquePtr<Chaos::FSimModuleTree> SimModuleTree;	/* Simulation modules stored in tree structure */
	Chaos::FAllInputs SimInputData;
	FModuleInputContainer ControlInputsCopy;
	FModuleInputContainer StateInputsCopy;

	bool bUsingNetworkPhysicsPrediction;

	/** Current control inputs that is being used on the PT */
	FModularVehicleInputs VehicleInputs;
	EModuleInputQuantizationType InputQuantizationType = EModuleInputQuantizationType::Default_16Bits;
	FInputNameMap InputNameMap;
	FInputNameMap StateNameMap;
	FTransactionallySafeRWLock InputConfigurationLock;
	FTransactionallySafeRWLock TreeConfigurationLock;

	int8 NetMode;

	int32 TestInputBufferStartFrame = -1;
	bool bIsLoopingTestInputBuffer = false;
	bool ImplementsTestBuffer() { return TestInputBuffer.Num() > 0; }
	bool ImplementsLoopingTestBuffer() { return bIsLoopingTestInputBuffer; }
	TArray<FModuleInputContainer> TestInputBuffer;

	/** Guards only NextTreeUpdatesInternal. Kept apart from TreeConfigurationLock so the game thread never waits on the
	  * simulation: it appends from inside the physics scene write lock, while the simulation holds TreeConfigurationLock
	  * across scene queries that take the scene read lock. */
	FTransactionallySafeRWLock PendingTreeUpdatesLock;
	TArray<Chaos::FSimTreeUpdates> NextTreeUpdatesInternal;
	TArray<Chaos::FCreatedModule> NewlyCreatedModuleGuids;
	uint32 SimTreeRevision = 0;

	/** Physics thread only. Output data from an earlier step, refilled by FillOutputState when the tree layout is unchanged. */
	TUniquePtr<FModularVehicleAsyncOutput> ReusableOutput;
	TArray<Chaos::FSimOutputData*> ReusableOutputData;
	TArray<int32> ReusableOutputNodes;
	uint64 ReusableOutputLayoutId = 0;
	uint64 OutputLayoutId = 0;
	uint32 OutputLayoutRevision = 0;

	void DeleteReusableOutputData();

	/** Physics thread only. Set when ActionTreeUpdates adds modules; the state history replication structure is then regenerated on the physics thread. */
	bool bReplicationStructureDirty = false;

	Chaos::FPBDRigidParticleHandle* RootParticle = nullptr; // cached root particle

	/** Keyed by frame: a resim replays past frames, and a single snapshot would be applied to
	  * frames it was never captured on. */
	struct FSuspensionRaycastCacheFrame
	{
		int32 PhysicsFrame = INDEX_NONE;
		bool bValid = false;
		/** Scene body generation when written; GroundParticle and HitProxy may be freed once it changes. */
		uint32 SceneBodyGeneration = 0;
		TArray<FCachedSuspensionRaycast> Raycasts;
	};

	/** Suspension overlap query filter, rebuilt only when its inputs change. Physics thread only. */
	struct FSuspensionQueryFilterCache
	{
		const Chaos::Filter::FQueryFilterData& Get(ECollisionChannel InChannel, const FCollisionQueryParams& InParams, const FCollisionResponseParams& InResponseParams);

	private:
		Chaos::Filter::FQueryFilterData FilterData;
		FCollisionResponseContainer Responses;
		ECollisionChannel Channel = ECC_MAX;
		FMaskFilter IgnoreMask = 0;
		bool bTraceComplex = false;
		bool bValid = false;
	};

	FSuspensionQueryFilterCache SuspensionQueryFilterCache;

	// Must cover the deepest resim; past that we fall back to a live trace.
	static constexpr int32 SuspensionRaycastCacheSize = 64;

	TArray<FSuspensionRaycastCacheFrame> SuspensionRaycastCache;

	/** The cache entry written on PhysicsFrame, or null if that frame has none. Physics thread only. */
	UE_API const FSuspensionRaycastCacheFrame* FindSuspensionRaycastCache(const int32 PhysicsFrame) const;
	/**
	 * The slot for PhysicsFrame. If the slot holds another frame, it is retagged to PhysicsFrame and marked invalid.
	 * Needs a cache with all its slots, which a non-null FindSuspensionRaycastCache result shows. Physics thread only.
	 */
	UE_API FSuspensionRaycastCacheFrame& AcquireSuspensionRaycastCache(const int32 PhysicsFrame);
	void InvalidateSuspensionRaycastCache();

	/**
	 * Marks every cached suspension raycast frame stale. Call when a physics body is unregistered, before it leaves the
	 * scene (game thread) and before it is freed (physics thread). Thread safe.
	 */
	UE_API static void NotifySceneBodyUnregistered();

	/** Marks every wheel ground body stale. Call on the physics thread during the solver's end-of-step destroy pass, before the next step simulates. */
	UE_API static void NotifySceneBodyFreed();

	/**
	 * Clears every wheel's ground body when the solver has freed a physics body since the last call. A wheel keeps the body
	 * of its last suspension raycast; under ManualOverride the module tree reads it in Simulate before the vehicle callback
	 * traces again, and a callback that returns early keeps it for many steps, so the body may already be freed.
	 * Physics thread only; call before the module tree simulates.
	 */
	void ClearGroundBodiesIfBodyFreed();

	/** Freed body generation at the last ClearGroundBodiesIfBodyFreed. Physics thread only. */
	uint32 GroundBodyFreedGeneration = 0;

	FModularVehicleSimulationCallback VehicleSimulationCallback;

	/** When bound, runs instead of the module tree's post-solve walk, so the module post-solve work is up to the callback. Runs under the tree configuration read lock. */
	FModularVehiclePostSolveCallback PostSolveCallback;

	/** When bound, runs instead of the module tree's contact modification walk, so the module contact modification is up to the callback. Runs under the tree configuration read lock. */
	FModularVehicleContactModificationCallback ContactModificationCallback;

	/**
	 * Dispatched from FModularVehicleAsyncInput::ProcessInputs on locally
	 * controlled, non-resim steps, before this step's inputs are assigned and recorded.
	 */
	FModularVehiclePreInputRecordCallback PreInputRecordCallback;

	/** Optional. Unbound, each suspension raycast uses the line trace result as is. */
	FModularVehicleSuspensionRaycastRefineCallback SuspensionRaycastRefineCallback;

	/** Optional. Unbound, the suspension raycast step walks the module tree for its wheels and suspensions. */
	FModularVehicleGatherRaycastSuspensionsCallback GatherRaycastSuspensionsCallback;
};

#undef UE_API
