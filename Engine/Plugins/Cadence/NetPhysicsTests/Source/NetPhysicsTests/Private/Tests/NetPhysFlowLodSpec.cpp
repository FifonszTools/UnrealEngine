// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/PhysicsObject.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/World.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "NetPhysTestSpec.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/PhysicsInterfaceUtils.h"
#include "PhysicsReplicationLODInterface.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

#include <atomic>

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private
{
	/** The physics thread half of a case's own LOD: counts the queries and answers every one with an alignment further back than any prediction. */
	class FNetPhysTestLodAsync : public IPhysicsReplicationLODAsync
	{
	public:
		virtual bool IsEnabled() const override
		{
			return true;
		}

		virtual void RegisterFocalPoint_Internal(Chaos::FConstPhysicsObjectHandle PhysicsObject) override
		{
		}

		virtual void UnregisterFocalPoint_Internal(Chaos::FConstPhysicsObjectHandle PhysicsObject) override
		{
		}

		virtual FPhysicsRepLodData* GetLODData_Internal(Chaos::FConstPhysicsObjectHandle PhysicsObject, const uint32 LODFlags) override
		{
			NumQueries.fetch_add(1);
			Data.Reset();
			Data.DataAssigned = true;
			Data.AlignedTime = 1000.0f;
			Data.AlignedFrame = 1;
			return &Data;
		}

		std::atomic<int32> NumQueries{ 0 };

	private:
		FPhysicsRepLodData Data;
	};

	/** The game thread half of a case's own LOD. */
	class FNetPhysTestLod : public IPhysicsReplicationLOD
	{
	public:
		explicit FNetPhysTestLod(const TSharedRef<FNetPhysTestLodAsync, ESPMode::ThreadSafe>& InAsync)
			: Async(InAsync)
		{
		}

		virtual void SetEnabled(const bool bInEnabled) override
		{
		}

		virtual bool IsEnabled() const override
		{
			return true;
		}

		virtual void RegisterFocalPoint_External(const UPrimitiveComponent* Component, FName BoneName) override
		{
		}

		virtual void UnregisterFocalPoint_External(const UPrimitiveComponent* Component, FName BoneName) override
		{
		}

		virtual void RegisterFocalPoint_External(Chaos::FConstPhysicsObjectHandle PhysicsObject) override
		{
		}

		virtual void UnregisterFocalPoint_External(Chaos::FConstPhysicsObjectHandle PhysicsObject) override
		{
		}

		virtual IPhysicsReplicationLODAsync* GetPhysicsReplicationLOD_Internal() override
		{
			return &Async.Get();
		}

	private:
		const TSharedRef<FNetPhysTestLodAsync, ESPMode::ThreadSafe> Async;
	};

	/** Makes the LOD of every physics scene created while it is the engine's factory, and leaves physics replication itself to the factory it replaced. */
	class FNetPhysTestLodFactory : public IPhysicsReplicationFactory
	{
	public:
		explicit FNetPhysTestLodFactory(const TSharedPtr<IPhysicsReplicationFactory>& InPrevious)
			: Previous(InPrevious)
		{
		}

		virtual ~FNetPhysTestLodFactory() = default;

		virtual TUniquePtr<IPhysicsReplication> CreatePhysicsReplication(FPhysScene* OwningPhysScene) override
		{
			return Previous.IsValid() ? Previous->CreatePhysicsReplication(OwningPhysScene) : nullptr;
		}

		virtual TUniquePtr<IPhysicsReplicationLOD> CreatePhysicsReplicationLOD(FPhysScene* OwningPhysScene) override
		{
			/** The factory keeps the physics thread half alive past the scene, so the solver's pointer to it never dangles. */
			const TSharedRef<FNetPhysTestLodAsync, ESPMode::ThreadSafe> Async = MakeShared<FNetPhysTestLodAsync, ESPMode::ThreadSafe>();
			Asyncs.Add(Async);
			Chaos::FPhysicsSolver* Solver = OwningPhysScene ? OwningPhysScene->GetSolver() : nullptr;
			if (Solver != nullptr)
			{
				Solver->EnqueueCommandImmediate([Solver, Async]()
				{
					Solver->SetPhysicsReplicationLOD_Internal(&Async.Get());
				});
			}
			return MakeUnique<FNetPhysTestLod>(Async);
		}

		int32 GetNumCreated() const
		{
			return Asyncs.Num();
		}

		int32 GetNumQueries() const
		{
			int32 NumQueries = 0;
			for (int32 Index = 0; Index < Asyncs.Num(); ++Index)
			{
				NumQueries += Asyncs[Index]->NumQueries.load();
			}
			return NumQueries;
		}

	private:
		TSharedPtr<IPhysicsReplicationFactory> Previous;
		TArray<TSharedRef<FNetPhysTestLodAsync, ESPMode::ThreadSafe>> Asyncs;
	};
}

/** Flow.Lod: which timeline the physics replication LOD puts a body on by its distance to a focal particle, who the focal particle is, and the simulation decay. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowLodSpec, "Flow.Lod", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** How a case makes the owner's pawn a focal particle in the owner's world. */
	enum class EFocal : uint8
	{
		None,
		/** The call game code makes on the actor. */
		Api,
		/** Network physics settings whose data asset has the focal particle toggle, in both client worlds. */
		Asset,
	};

	/** How the LOD of a case is turned on or off. */
	enum class ELodSwitch : uint8
	{
		/** Project setting on, console variable -1. */
		ProjectOnVariableOff,
		/** Project setting off, console variable 1. */
		ProjectOffVariableOn,
		/** Project setting off, console variable 0, turned on through the scene's LOD in the owner's world. */
		ApiOnOwner,
	};

	/** The share of a free step that a body's steps make in one world, over the steps a case judged. */
	struct FStepRatios
	{
		int32 NumSteps = 0;
		double Min = TNumericLimits<double>::Max();
		double Max = TNumericLimits<double>::Lowest();

		void Add(double Ratio)
		{
			++NumSteps;
			Min = FMath::Min(Min, Ratio);
			Max = FMath::Max(Max, Ratio);
		}

		bool IsWithin(double Expected, double Tolerance) const
		{
			return NumSteps > 0 && Min >= Expected - Tolerance && Max <= Expected + Tolerance;
		}
	};

	/** Fixture options with the LOD's project setting as given. */
	UE::NetPhysics::Tests::FNetPhysFixtureOptions MakeLodOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bProjectSetting) const;
	/** Waits until every world has every body and the owner controls the pawn, then lets the scene settle. False when the scene did not come up. */
	bool WaitForScene(UE::NetPhysics::Tests::FNetPhysBodyId Pawn);
	/** A body resting on the floor at X; the focal pawn is at the origin. */
	UE::NetPhysics::Tests::FNetPhysBodyId SpawnRestingBody(double X);
	/** A body without gravity or damping, level with the pawn's centre. */
	UE::NetPhysics::Tests::FNetPhysBodyId SpawnFloatingBody(double X, double Y);
	/** Gives a floating body a velocity on one server frame in every world, so it moves in step everywhere; returns that frame. */
	int32 StartDrift(UE::NetPhysics::Tests::FNetPhysBodyId Body, const FVector& Velocity, int32 StartServerFrame);
	/** Lets 30 frames pass, then judges the 30 after them: the statuses read after this are of a settled scene. */
	void SettleAndJudgeStatuses();
	/** Checks that the body had a target on the client and showed one effective mode and one fallback reason on every frame since the summaries were reset. */
	bool CheckStatus(const TCHAR* Id, const TCHAR* What, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 ClientIndex, EPhysicsReplicationMode Mode, EPhysicsReplicationFallbackReason Reason);
	/** A body the LOD leaves on, or puts on, Resimulation: the status has no fallback reason then, because the effective mode is the requested one. */
	bool CheckPredicted(const TCHAR* Id, const TCHAR* What, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 ClientIndex);
	/** A body the LOD puts on PredictiveInterpolation. */
	bool CheckInterpolated(const TCHAR* Id, const TCHAR* What, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 ClientIndex);
	/** The largest distance of the body on the owner from the server's at the same server frame over the last frames both recorded; a huge value without a common frame. */
	double MeasureOwnerErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body);
	/** How many frames the body on the owner, as the owner first simulated each frame, trails the server's at the same server frame along Y, averaged over the last NumFrames frames; the body moves along Y at SpeedCmPerSecond. */
	double MeasureLagFrames(UE::NetPhysics::Tests::FNetPhysBodyId Body, double SpeedCmPerSecond, int32 NumFrames, int32& OutNumFramesCompared);
	/** Feeds the owner's forward rows of a body over the last NumFrames frames the server recorded into the hash: for a body the owner resimulates whose rows in the observer's world, where it is interpolated, are left out. */
	void AddOwnerRowsToHash(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumFrames);
	/** The body's change of Z velocity per step as a share of gravity's, over the airborne steps of one world in a range of server frames: the steps inside resimulations or the forward steps no resimulation ends on. */
	FStepRatios MeasureFallRatios(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, bool bResimSteps);

	/** LOD-01: three Resimulation targets and no focal particle, the LOD off (with a focal particle registered all the same) or on. */
	void RunWithoutFocal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bLodOn);
	/** LOD-02: the pawn made focal as given; a body near it, a body far from it and a body near that one. */
	void RunFocalRegistration(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, EFocal Focal, bool bRepointComponent);
	/** LOD-03: four moving bodies, one in each zone around the focal pawn. */
	void RunZones(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** LOD-04: a body 26 m from the focal pawn, on the same plank as the pawn or, for the control, on the floor. */
	void RunIsland(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bPlank);
	/** LOD-05: a body moving away from the focal pawn through every zone. */
	void RunCrossing(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** LOD-06a and b: the pawn hops on the server while the simulation decay console variables of the network physics component are set. */
	void RunComponentDecay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bEnable, bool bDynamic);
	/** LOD-06c: a body in the part of the transition where the LOD decays its resimulation. */
	void RunLodDecay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** LOD-07a and b: two focal bodies 40 m apart, registered in one order or the other. */
	void RunTwoFocal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bFarFirst);
	/** LOD-07c: the focal body is destroyed. */
	void RunFocalDestroyed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** LOD-07d: the pawn, focal by its settings, is given to the other client. */
	void RunPossession(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);
	/** LOD-08a to c: the LOD switched as given, the pawn focal, a body near and a body far. */
	void RunSwitch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ELodSwitch Switch);
	/** LOD-08d: the engine's LOD replaced through the physics replication factory. */
	void RunCustomLod(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double ToleranceCm = 2.0;
	/** Centre distances from the focal pawn along X: inside the full prediction distance, and past where the LOD's time alignment exceeds any prediction the default lag gives (about 2600 cm). */
	static constexpr double NearX = 250.0;
	static constexpr double FarX = 4000.0;
	/** Between them: where the alignment is under and over the share of the prediction that the transition hands to extrapolation. */
	static constexpr double DecayX = 1000.0;
	static constexpr double ExtrapolationX = 2200.0;
	/** The centre distance at which the time alignment starts with the default settings and two 100 cm boxes: both radii (86.6 cm each) plus 0.8 of the base distance of 200 + 0.75 x 86.6 cm. */
	static constexpr double FullPredictionCentreDistance = 385.167;
	/** Seconds of alignment per cm beyond that distance: the default 0.15 ms per cm. */
	static constexpr double SecondsPerCm = 0.00015;
	static constexpr double GravityCmPerSecondSquared = 980.0;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowLodSpec)

void FNetPhysFlowLodSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability Needs = ENetPhysHostCapability::Body | ENetPhysHostCapability::Pawn;

		/** No separate control: the two halves of the row are each other's. */
		Case(TEXT("LOD-01a Off"), [this, Context]()
		{
			RunWithoutFocal(Context, /*bLodOn*/ false);
		}, Needs);

		Case(TEXT("LOD-01b On without a focal particle"), [this, Context]()
		{
			RunWithoutFocal(Context, /*bLodOn*/ true);
		}, Needs);

		Case(TEXT("LOD-02a.ByBehaviour Focal registration by the API"), [this, Context]()
		{
			RunFocalRegistration(Context, EFocal::Api, /*bRepointComponent*/ false);
		}, Needs);

		Control(TEXT("LOD-02a.ByBehaviour"), { TEXT("LOD-02a.1"), TEXT("LOD-02a.2") }, [this, Context]()
		{
			RunFocalRegistration(Context, EFocal::None, /*bRepointComponent*/ false);
		}, Needs);

		Case(TEXT("LOD-02b.ByBehaviour Focal registration by the asset toggle"), [this, Context]()
		{
			RunFocalRegistration(Context, EFocal::Asset, /*bRepointComponent*/ false);
		}, Needs);

		Case(TEXT("LOD-02c.ByBehaviour Focal particle after SetPhysicsObject"), [this, Context]()
		{
			RunFocalRegistration(Context, EFocal::Asset, /*bRepointComponent*/ true);
		}, Needs);

		Case(TEXT("LOD-03 Bodies near, between and far"), [this, Context]()
		{
			RunZones(Context);
		}, Needs);

		Case(TEXT("LOD-04 Body in the focal particle's island, far away"), [this, Context]()
		{
			RunIsland(Context, /*bPlank*/ true);
		}, Needs);

		Control(TEXT("LOD-04"), { TEXT("LOD-04.2") }, [this, Context]()
		{
			RunIsland(Context, /*bPlank*/ false);
		}, Needs);

		Case(TEXT("LOD-05 Body crossing the zones while moving"), [this, Context]()
		{
			RunCrossing(Context);
		}, Needs);

		Case(TEXT("LOD-06a Simulation decay of the network physics component, static time scale"), [this, Context]()
		{
			RunComponentDecay(Context, /*bEnable*/ true, /*bDynamic*/ false);
		}, Needs);

		Control(TEXT("LOD-06a"), { TEXT("LOD-06a.2"), TEXT("LOD-06a.3") }, [this, Context]()
		{
			RunComponentDecay(Context, /*bEnable*/ false, /*bDynamic*/ false);
		}, Needs);

		Case(TEXT("LOD-06b Simulation decay of the network physics component, dynamic time scale"), [this, Context]()
		{
			RunComponentDecay(Context, /*bEnable*/ true, /*bDynamic*/ true);
		}, Needs);

		Case(TEXT("LOD-06c Simulation decay in the LOD's transition"), [this, Context]()
		{
			RunLodDecay(Context);
		}, Needs);

		Case(TEXT("LOD-07a Two focal particles, the far one registered first"), [this, Context]()
		{
			RunTwoFocal(Context, /*bFarFirst*/ true);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LOD-07b Two focal particles, the near one registered first"), [this, Context]()
		{
			RunTwoFocal(Context, /*bFarFirst*/ false);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LOD-07c Focal particle destroyed"), [this, Context]()
		{
			RunFocalDestroyed(Context);
		}, ENetPhysHostCapability::Body);

		Case(TEXT("LOD-07d Focus moves with possession"), [this, Context]()
		{
			RunPossession(Context);
		}, Needs);

		Case(TEXT("LOD-08a Override console variable off against the project setting on"), [this, Context]()
		{
			RunSwitch(Context, ELodSwitch::ProjectOnVariableOff);
		}, Needs);

		Case(TEXT("LOD-08b Override console variable on against the project setting off"), [this, Context]()
		{
			RunSwitch(Context, ELodSwitch::ProjectOffVariableOn);
		}, Needs);

		Case(TEXT("LOD-08c Turned on through the scene in one world"), [this, Context]()
		{
			RunSwitch(Context, ELodSwitch::ApiOnOwner);
		}, Needs);

		Case(TEXT("LOD-08d Custom LOD through the factory"), [this, Context]()
		{
			RunCustomLod(Context);
		}, Needs);
	});
}

UE::NetPhysics::Tests::FNetPhysFixtureOptions FNetPhysFlowLodSpec::MakeLodOptions(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bProjectSetting) const
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.PhysicsSettings.PhysicsPrediction.PhysicsReplicationLODSettings.bEnablePhysicsReplicationLOD = bProjectSetting;
	return Options;
}

bool FNetPhysFlowLodSpec::WaitForScene(UE::NetPhysics::Tests::FNetPhysBodyId Pawn)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	if (Pawn.IsValid())
	{
		const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
		if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
		{
			return false;
		}
	}
	return Fixture.TickPhysicsFrames(30);
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysFlowLodSpec::SpawnRestingBody(double X)
{
	using namespace UE::NetPhysics::Tests;

	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams Params;
	Params.Location = FVector(X, 0.0, Host.GetBodyHalfHeight() + 1.0);
	return Host.SpawnBody(Params);
}

UE::NetPhysics::Tests::FNetPhysBodyId FNetPhysFlowLodSpec::SpawnFloatingBody(double X, double Y)
{
	using namespace UE::NetPhysics::Tests;

	IHost& Host = Fixture.GetHost();
	FNetPhysBodyParams Params;
	Params.Location = FVector(X, Y, Host.GetBodyHalfHeight() + 1.0);
	Params.bEnableGravity = false;
	Params.LinearDamping = 0.0f;
	return Host.SpawnBody(Params);
}

int32 FNetPhysFlowLodSpec::StartDrift(UE::NetPhysics::Tests::FNetPhysBodyId Body, const FVector& Velocity, int32 StartServerFrame)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysScriptedForce Drift;
	Drift.BodyIndex = Body.Index;
	Drift.Acceleration = Velocity / Fixture.GetStepSeconds();
	Drift.StartServerFrame = StartServerFrame;
	Drift.EndServerFrame = StartServerFrame + 1;
	Fixture.GetRecorder().AddScriptedForce(Drift);
	return StartServerFrame;
}

void FNetPhysFlowLodSpec::SettleAndJudgeStatuses()
{
	Fixture.TickPhysicsFrames(30);
	Fixture.ResetStatusSummaries();
	Fixture.TickPhysicsFrames(30);
}

bool FNetPhysFlowLodSpec::CheckStatus(const TCHAR* Id, const TCHAR* What, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 ClientIndex, EPhysicsReplicationMode Mode, EPhysicsReplicationFallbackReason Reason)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Body, ClientIndex);
	const uint32 ModeBit = FNetPhysBodyStatusSummary::GetModeBit(Mode);
	const uint32 ReasonBit = 1u << static_cast<uint32>(Reason);
	return Check(Id, Summary.NumPollsWithTarget > 0 && Summary.EffectiveModesSeen == ModeBit && Summary.FallbackReasonsSeen == ReasonBit,
		FString::Printf(TEXT("%s on client %d: effective mode %d with fallback reason %d expected on every frame with a target; %d frames with a target, modes seen 0x%x (expected 0x%x), reasons seen 0x%x (expected 0x%x)"),
			What, ClientIndex, static_cast<int32>(Mode), static_cast<int32>(Reason), Summary.NumPollsWithTarget, Summary.EffectiveModesSeen, ModeBit, Summary.FallbackReasonsSeen, ReasonBit));
}

bool FNetPhysFlowLodSpec::CheckPredicted(const TCHAR* Id, const TCHAR* What, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 ClientIndex)
{
	return CheckStatus(Id, What, Body, ClientIndex, EPhysicsReplicationMode::Resimulation, EPhysicsReplicationFallbackReason::None);
}

bool FNetPhysFlowLodSpec::CheckInterpolated(const TCHAR* Id, const TCHAR* What, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 ClientIndex)
{
	return CheckStatus(Id, What, Body, ClientIndex, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationFallbackReason::ReplicationLOD);
}

double FNetPhysFlowLodSpec::MeasureOwnerErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body)
{
	using namespace UE::NetPhysics::Tests;

	/** The server trails the owner, so the newest frames both have are the server's newest. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(FNetPhysFixture::GetClientWorldIndex(OwnerClient), FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - 4, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	return NumFramesCompared > 0 ? ErrorCm : TNumericLimits<double>::Max();
}

double FNetPhysFlowLodSpec::MeasureLagFrames(UE::NetPhysics::Tests::FNetPhysBodyId Body, double SpeedCmPerSecond, int32 NumFrames, int32& OutNumFramesCompared)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	double SumCm = 0.0;
	OutNumFramesCompared = 0;
	for (int32 ServerFrame = LatestServerFrame - NumFrames + 1; ServerFrame <= LatestServerFrame; ++ServerFrame)
	{
		/** The owner's forward row: where the body was when the owner first reached the frame, which is what the owner showed. A resimulation's row of the same frame starts from the server's state. */
		FNetPhysStateRow ServerRow;
		FNetPhysStateRow OwnerRow;
		if (Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, ServerRow) && Recorder.FindStateInPass(OwnerWorld, Body.Index, ServerFrame, 0, OwnerRow))
		{
			SumCm += ServerRow.Position.Y - OwnerRow.Position.Y;
			++OutNumFramesCompared;
		}
	}
	return OutNumFramesCompared > 0 ? SumCm / OutNumFramesCompared / (SpeedCmPerSecond * Fixture.GetStepSeconds()) : 0.0;
}

void FNetPhysFlowLodSpec::AddOwnerRowsToHash(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 NumFrames)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	for (int32 ServerFrame = LatestServerFrame - NumFrames + 1; ServerFrame <= LatestServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		if (Recorder.FindStateInPass(OwnerWorld, Body.Index, ServerFrame, 0, Row))
		{
			RecorderHash.Add(LatestServerFrame - ServerFrame);
			RecorderHash.Add(Row.Position.X);
			RecorderHash.Add(Row.Position.Y);
			RecorderHash.Add(Row.Position.Z);
		}
	}
}

FNetPhysFlowLodSpec::FStepRatios FNetPhysFlowLodSpec::MeasureFallRatios(int32 WorldIndex, UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32 ToServerFrame, bool bResimSteps)
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const double FreeStep = -GravityCmPerSecondSquared * Fixture.GetStepSeconds();
	/** Well off the floor, so nothing but gravity changes the velocity. */
	const double MinHeight = Fixture.GetHost().GetBodyHalfHeight() + 20.0;
	FStepRatios Ratios;
	const int32 NumResims = Recorder.NumResims(WorldIndex);
	if (bResimSteps)
	{
		for (int32 ResimIndex = 0; ResimIndex < NumResims; ++ResimIndex)
		{
			const FNetPhysResimRow Resim = Recorder.GetResim(WorldIndex, ResimIndex);
			if (Resim.HeadLocalFrame == INDEX_NONE || Resim.StartServerFrame < FromServerFrame || Resim.StartServerFrame > ToServerFrame)
			{
				continue;
			}
			/** From the third step on: a step at whose start a server state is applied starts from that state and not from the step before it. */
			const int32 NumFrames = Resim.HeadLocalFrame - Resim.StartLocalFrame;
			for (int32 FrameIndex = 2; FrameIndex + 1 < NumFrames; ++FrameIndex)
			{
				FNetPhysStateRow Row;
				FNetPhysStateRow NextRow;
				if (Recorder.FindStateInPass(WorldIndex, Body.Index, Resim.StartServerFrame + FrameIndex, ResimIndex + 1, Row) && Recorder.FindStateInPass(WorldIndex, Body.Index, Resim.StartServerFrame + FrameIndex + 1, ResimIndex + 1, NextRow)
					&& Row.Position.Z > MinHeight && NextRow.Position.Z > MinHeight)
				{
					Ratios.Add((NextRow.LinearVelocity.Z - Row.LinearVelocity.Z) / FreeStep);
				}
			}
		}
		return Ratios;
	}

	/** A forward step that a resimulation ends on starts from what the resimulation left, not from the forward step before it. */
	TArray<int32> HeadServerFrames;
	for (int32 ResimIndex = 0; ResimIndex < NumResims; ++ResimIndex)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(WorldIndex, ResimIndex);
		if (Resim.HeadLocalFrame != INDEX_NONE)
		{
			HeadServerFrames.Add(Resim.StartServerFrame + (Resim.HeadLocalFrame - Resim.StartLocalFrame));
		}
	}
	for (int32 ServerFrame = FromServerFrame; ServerFrame < ToServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		if (!HeadServerFrames.Contains(ServerFrame + 1) && Recorder.FindStateInPass(WorldIndex, Body.Index, ServerFrame, 0, Row) && Recorder.FindStateInPass(WorldIndex, Body.Index, ServerFrame + 1, 0, NextRow)
			&& Row.Position.Z > MinHeight && NextRow.Position.Z > MinHeight)
		{
			Ratios.Add((NextRow.LinearVelocity.Z - Row.LinearVelocity.Z) / FreeStep);
		}
	}
	return Ratios;
}

void FNetPhysFlowLodSpec::RunWithoutFocal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bLodOn)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeLodOptions(Context, bLodOn)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	const FNetPhysBodyId Near = SpawnRestingBody(NearX);
	const FNetPhysBodyId Far = SpawnRestingBody(FarX);
	if (!WaitForScene(Pawn))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	if (!bLodOn)
	{
		/** A focal particle registered while the LOD is off changes nothing either. */
		Host.SetBodyLodFocal(Pawn, OwnerWorld, true);
	}
	Fixture.TickPhysicsFrames(30);

	Fixture.ResetStatusSummaries();
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 NumObserverResimsBefore = Recorder.NumResims(ObserverWorld);
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	Fixture.DisplaceOnClient(Far, OwnerClient, FVector(0.0, 50.0, 0.0));
	Fixture.TickPhysicsFrames(90);

	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	const int32 NumObserverResims = Recorder.NumResims(ObserverWorld) - NumObserverResimsBefore;
	const double FarErrorCm = MeasureOwnerErrorNow(Far);
	LogValue(TEXT("OwnerResims"), NumOwnerResims);
	LogValue(TEXT("ObserverResims"), NumObserverResims);
	LogValue(TEXT("MovedBodyOwnerErrorCm"), FarErrorCm);

	const FNetPhysBodyId Bodies[] = { Pawn, Near, Far };
	const TCHAR* BodyNames[] = { TEXT("the pawn"), TEXT("the near body"), TEXT("the far body") };
	if (!bLodOn)
	{
		for (int32 BodyIndex = 0; BodyIndex < UE_ARRAY_COUNT(Bodies); ++BodyIndex)
		{
			CheckPredicted(TEXT("LOD-01a.1"), BodyNames[BodyIndex], Bodies[BodyIndex], OwnerClient);
			CheckPredicted(TEXT("LOD-01a.1"), BodyNames[BodyIndex], Bodies[BodyIndex], ObserverClient);
		}
		Check(TEXT("LOD-01a.2"), NumOwnerResims == 1 && NumObserverResims == 0, FString::Printf(TEXT("with the LOD off the owner resimulated %d times for the far body it moved 50 cm (one expected) and the observer %d times (none expected)"), NumOwnerResims, NumObserverResims));
		Check(TEXT("LOD-01a.3"), FarErrorCm <= ToleranceCm, FString::Printf(TEXT("the moved body on the owner is %.3f cm from the server's at the same server frame 90 frames later; tolerance %.1f cm"), FarErrorCm, ToleranceCm));
		Recorder.AddRowsToHash(RecorderHash, DisplaceFrame);
		return;
	}

	/** Characterization: with the LOD on and no focal particle every stamped target runs PredictiveInterpolation, the owner's own pawn included. */
	for (int32 BodyIndex = 0; BodyIndex < UE_ARRAY_COUNT(Bodies); ++BodyIndex)
	{
		CheckInterpolated(TEXT("LOD-01b.1"), BodyNames[BodyIndex], Bodies[BodyIndex], OwnerClient);
		CheckInterpolated(TEXT("LOD-01b.1"), BodyNames[BodyIndex], Bodies[BodyIndex], ObserverClient);
	}
	Check(TEXT("LOD-01b.2"), NumOwnerResims == 0 && NumObserverResims == 0, FString::Printf(TEXT("with the LOD on and no focal particle the owner resimulated %d times for the body it moved 50 cm and the observer %d times, none expected: no target runs Resimulation"), NumOwnerResims, NumObserverResims));
	Check(TEXT("LOD-01b.3"), FarErrorCm <= ToleranceCm, FString::Printf(TEXT("the moved body on the owner is %.3f cm from the server's at the same server frame 90 frames later; tolerance %.1f cm"), FarErrorCm, ToleranceCm));

	/** PredictiveInterpolation corrects by the measured ping, which is wall-clock time, so the client rows differ between runs. */
	const int32 PingDependentBodies[] = { Pawn.Index, Near.Index, Far.Index };
	Recorder.AddRowsToHash(RecorderHash, DisplaceFrame, PingDependentBodies);
}

void FNetPhysFlowLodSpec::RunFocalRegistration(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, EFocal Focal, bool bRepointComponent)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeLodOptions(Context, /*bProjectSetting*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	const FNetPhysBodyId Near = SpawnRestingBody(NearX);
	const FNetPhysBodyId Far = SpawnRestingBody(FarX);
	const FNetPhysBodyId NearFar = SpawnRestingBody(FarX + NearX);
	if (!WaitForScene(Pawn))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const bool bByAsset = Focal == EFocal::Asset;
	const TCHAR* FocalCheckId = bRepointComponent ? TEXT("LOD-02c.1") : (bByAsset ? TEXT("LOD-02b.1") : TEXT("LOD-02a.1"));
	const TCHAR* NearCheckId = bRepointComponent ? TEXT("LOD-02c.2") : (bByAsset ? TEXT("LOD-02b.2") : TEXT("LOD-02a.2"));
	const TCHAR* FarCheckId = bRepointComponent ? TEXT("LOD-02c.3") : (bByAsset ? TEXT("LOD-02b.3") : TEXT("LOD-02a.3"));
	const TCHAR* ObserverCheckId = bRepointComponent ? TEXT("LOD-02c.4") : (bByAsset ? TEXT("LOD-02b.4") : TEXT("LOD-02a.4"));

	if (Focal == EFocal::Api)
	{
		Host.SetBodyLodFocal(Pawn, OwnerWorld, true);
	}
	else if (bByAsset)
	{
		/** The same settings on both clients, as a pawn class would carry them: the engine registers the pawn where it is the autonomous proxy and nowhere else. */
		Host.AddBodyLodFocalSettings(Pawn, OwnerWorld);
		Host.AddBodyLodFocalSettings(Pawn, ObserverWorld);
	}
	SettleAndJudgeStatuses();

	/** The zones lie around the registered particle: it and the body next to it stay on Resimulation, the bodies 40 m away are interpolated. */
	CheckPredicted(FocalCheckId, TEXT("the pawn made focal in the owner's world"), Pawn, OwnerClient);
	CheckPredicted(NearCheckId, TEXT("the body near the focal pawn"), Near, OwnerClient);
	CheckInterpolated(FarCheckId, TEXT("the body 40 m from the focal pawn"), Far, OwnerClient);
	CheckInterpolated(FarCheckId, TEXT("the body next to that one"), NearFar, OwnerClient);
	/** The observer's world has no focal particle: nothing was registered there, and the pawn is no autonomous proxy there for the asset toggle to register. */
	CheckInterpolated(ObserverCheckId, TEXT("the pawn, focal in the owner's world only,"), Pawn, ObserverClient);
	CheckInterpolated(ObserverCheckId, TEXT("the body near the pawn"), Near, ObserverClient);

	if (Focal == EFocal::Api)
	{
		/** Another particle registered instead: the zones move to it. */
		Host.SetBodyLodFocal(Pawn, OwnerWorld, false);
		Host.SetBodyLodFocal(Far, OwnerWorld, true);
		SettleAndJudgeStatuses();
		CheckPredicted(TEXT("LOD-02a.5"), TEXT("the far body, now the focal one,"), Far, OwnerClient);
		CheckPredicted(TEXT("LOD-02a.5"), TEXT("the body next to the new focal one"), NearFar, OwnerClient);
		CheckInterpolated(TEXT("LOD-02a.5"), TEXT("the pawn, no longer focal,"), Pawn, OwnerClient);
		CheckInterpolated(TEXT("LOD-02a.5"), TEXT("the body near the pawn"), Near, OwnerClient);

		/** Several calls between two physics steps: the last one for the body decides. */
		Host.SetBodyLodFocal(Far, OwnerWorld, false);
		Host.SetBodyLodFocal(Far, OwnerWorld, true);
		Host.SetBodyLodFocal(Far, OwnerWorld, false);
		SettleAndJudgeStatuses();
		CheckInterpolated(TEXT("LOD-02a.6"), TEXT("after unregister, register, unregister in one frame, the body next to the far one"), NearFar, OwnerClient);

		Host.SetBodyLodFocal(Far, OwnerWorld, true);
		Host.SetBodyLodFocal(Far, OwnerWorld, false);
		Host.SetBodyLodFocal(Far, OwnerWorld, true);
		SettleAndJudgeStatuses();
		CheckPredicted(TEXT("LOD-02a.7"), TEXT("after register, unregister, register in one frame, the body next to the far one"), NearFar, OwnerClient);
	}

	if (bRepointComponent)
	{
		/** The pawn's network physics component pointed at the far body in the owner's world: what the settings registered is the pawn's root, and that stays the focal particle. */
		Host.SetPawnPhysicsObject(Pawn, OwnerWorld, Far);
		SettleAndJudgeStatuses();
		CheckPredicted(TEXT("LOD-02c.5"), TEXT("after the pawn's component was pointed at the far body, the pawn"), Pawn, OwnerClient);
		CheckPredicted(TEXT("LOD-02c.5"), TEXT("after the pawn's component was pointed at the far body, the body near the pawn"), Near, OwnerClient);
		CheckInterpolated(TEXT("LOD-02c.6"), TEXT("after the pawn's component was pointed at the far body, that body"), Far, OwnerClient);
		CheckInterpolated(TEXT("LOD-02c.6"), TEXT("after the pawn's component was pointed at the far body, the body next to it"), NearFar, OwnerClient);
	}

	/** Every body runs PredictiveInterpolation in some world or phase, so the hash holds the server's rows and the resimulations. */
	const int32 PingDependentBodies[] = { Pawn.Index, Near.Index, Far.Index, NearFar.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex), PingDependentBodies);
}

void FNetPhysFlowLodSpec::RunZones(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeLodOptions(Context, /*bProjectSetting*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	/** The bodies drift along Y past the line through the pawn, so each keeps its distance within a few percent. */
	const double StartY = -150.0;
	const double SpeedCmPerSecond = 90.0;
	const double ZoneX[] = { NearX, DecayX, ExtrapolationX, FarX };
	const TCHAR* ZoneNames[] = { TEXT("Near"), TEXT("Decay"), TEXT("Extrapolation"), TEXT("Far") };
	FNetPhysBodyId Bodies[UE_ARRAY_COUNT(ZoneX)];
	for (int32 ZoneIndex = 0; ZoneIndex < UE_ARRAY_COUNT(ZoneX); ++ZoneIndex)
	{
		Bodies[ZoneIndex] = SpawnFloatingBody(ZoneX[ZoneIndex], StartY);
	}
	if (!WaitForScene(Pawn))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	Host.SetBodyLodFocal(Pawn, OwnerWorld, true);
	Fixture.TickPhysicsFrames(30);

	const int32 StartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30;
	for (int32 ZoneIndex = 0; ZoneIndex < UE_ARRAY_COUNT(ZoneX); ++ZoneIndex)
	{
		StartDrift(Bodies[ZoneIndex], FVector(0.0, SpeedCmPerSecond, 0.0), StartFrame);
	}
	Fixture.TickPhysicsFrames(75);
	Fixture.ResetStatusSummaries();
	const int32 NumFramesJudged = 45;
	Fixture.TickPhysicsFrames(NumFramesJudged);
	const double OwnerLeadFrames = Fixture.GetUpcomingServerFrame(OwnerWorld) - Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	LogValue(TEXT("OwnerLeadFrames"), OwnerLeadFrames);
	LogValue(TEXT("OwnerResimsTotal"), Fixture.GetRecorder().NumResims(OwnerWorld));

	/** A zone that leaves the body on Resimulation shows no fallback reason; the reason is set where the LOD changed the mode. */
	const bool bZonePredicted[] = { true, true, false, false };
	const TCHAR* ModeCheckIds[] = { TEXT("LOD-03.1.Near"), TEXT("LOD-03.1.Decay"), TEXT("LOD-03.1.Extrapolation"), TEXT("LOD-03.1.Far") };
	double LagFrames[UE_ARRAY_COUNT(ZoneX)];
	for (int32 ZoneIndex = 0; ZoneIndex < UE_ARRAY_COUNT(ZoneX); ++ZoneIndex)
	{
		if (bZonePredicted[ZoneIndex])
		{
			CheckPredicted(ModeCheckIds[ZoneIndex], ZoneNames[ZoneIndex], Bodies[ZoneIndex], OwnerClient);
		}
		else
		{
			CheckInterpolated(ModeCheckIds[ZoneIndex], ZoneNames[ZoneIndex], Bodies[ZoneIndex], OwnerClient);
		}
		int32 NumFramesCompared = 0;
		LagFrames[ZoneIndex] = MeasureLagFrames(Bodies[ZoneIndex], SpeedCmPerSecond, NumFramesJudged - 10, NumFramesCompared);
		LogValue(*FString::Printf(TEXT("LagFrames.%s"), ZoneNames[ZoneIndex]), LagFrames[ZoneIndex]);
		LogValue(*FString::Printf(TEXT("LagFramesCompared.%s"), ZoneNames[ZoneIndex]), NumFramesCompared);
	}

	/** The predicted timeline is the server's at the same server frame; the body moves 3 cm a frame, so the position tolerance is two thirds of a frame. */
	const double PredictedToleranceFrames = ToleranceCm / (SpeedCmPerSecond * Fixture.GetStepSeconds());
	Check(TEXT("LOD-03.2"), FMath::Abs(LagFrames[0]) <= PredictedToleranceFrames, FString::Printf(TEXT("the near body on the owner trails the server's at the same server frame by %.2f frames, expected the predicted timeline: within %.2f frames"), LagFrames[0], PredictedToleranceFrames));
	/** The interpolated timeline is behind the predicted one by what the owner runs ahead of the states it receives; half the owner's lead over the server is the least that can be. */
	Check(TEXT("LOD-03.3"), LagFrames[3] >= 0.5 * OwnerLeadFrames, FString::Printf(TEXT("the far body on the owner trails the server's at the same server frame by %.2f frames, expected the interpolated timeline: at least half the owner's lead of %.0f frames"), LagFrames[3], OwnerLeadFrames));
	Check(TEXT("LOD-03.4"), LagFrames[1] > PredictedToleranceFrames && LagFrames[1] < LagFrames[2] && LagFrames[2] <= LagFrames[3] + 1.0,
		FString::Printf(TEXT("the transition: the bodies between trail by %.2f and %.2f frames, expected more than the near body's tolerance of %.2f, rising with the distance, and no more than the far body's %.2f plus one"), LagFrames[1], LagFrames[2], PredictedToleranceFrames, LagFrames[3]));

	/** PredictiveInterpolation corrects by the measured ping, so its rows differ between runs: the extrapolated and the far body run it on the owner, and all four in the observer's world, which has no focal particle. */
	const int32 PingDependentBodies[] = { Bodies[0].Index, Bodies[1].Index, Bodies[2].Index, Bodies[3].Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, StartFrame, PingDependentBodies);
	AddOwnerRowsToHash(Bodies[0], NumFramesJudged - 10);
	AddOwnerRowsToHash(Bodies[1], NumFramesJudged - 10);
}

void FNetPhysFlowLodSpec::RunIsland(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bPlank)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeLodOptions(Context, /*bProjectSetting*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const double HalfHeight = Host.GetBodyHalfHeight();
	/** With the plank the pawn and the body stand on its two ends, 26 m apart: one island. Without it they stand on the floor, which joins no islands. */
	const double PlankThickness = bPlank ? 100.0 : 0.0;
	const double DistanceCm = 2600.0;
	FNetPhysBodyId Plank;
	if (bPlank)
	{
		FNetPhysBodyParams PlankParams;
		PlankParams.HalfExtent = FVector(0.5 * DistanceCm + 100.0, 50.0, 0.5 * PlankThickness);
		PlankParams.Location = FVector(0.5 * DistanceCm, 0.0, 0.5 * PlankThickness + 1.0);
		PlankParams.MassKg = 1000.0f;
		Plank = Host.SpawnBody(PlankParams);
	}
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, PlankThickness + HalfHeight + 2.0), OwnerClient);
	FNetPhysBodyParams BodyParams;
	BodyParams.Location = FVector(DistanceCm, 0.0, PlankThickness + HalfHeight + 2.0);
	const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
	if (!WaitForScene(Pawn))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	Host.SetBodyLodFocal(Pawn, OwnerWorld, true);
	SettleAndJudgeStatuses();

	/** Both still stand where they were put: the scene is the one the case is about. */
	FNetPhysStateRow PawnRow;
	FNetPhysStateRow BodyRow;
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	const bool bHasRows = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, LatestServerFrame, ENetPhysPass::Last, PawnRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, BodyRow);
	const double CentreDistanceCm = bHasRows ? FVector::Dist(PawnRow.Position, BodyRow.Position) : 0.0;
	LogValue(TEXT("CentreDistanceCm"), CentreDistanceCm);
	Check(TEXT("LOD-04.1"), bHasRows && FMath::Abs(CentreDistanceCm - DistanceCm) <= 10.0 && FMath::Abs(PawnRow.Position.Z - (PlankThickness + HalfHeight)) <= 5.0 && FMath::Abs(BodyRow.Position.Z - (PlankThickness + HalfHeight)) <= 5.0,
		FString::Printf(TEXT("on the server the pawn and the body rest %.1f cm apart at heights %.1f and %.1f, expected %.0f cm apart at %.0f"), CentreDistanceCm, PawnRow.Position.Z, BodyRow.Position.Z, DistanceCm, PlankThickness + HalfHeight));

	CheckPredicted(TEXT("LOD-04.2"), TEXT("the body 26 m from the focal pawn"), Body, OwnerClient);
	if (bPlank)
	{
		CheckPredicted(TEXT("LOD-04.3"), TEXT("the plank under both"), Plank, OwnerClient);
	}

	/** The control's body runs PredictiveInterpolation, which corrects by the measured ping. */
	const int32 PingDependentBodies[] = { Body.Index };
	Recorder.AddRowsToHash(RecorderHash, LatestServerFrame, bPlank ? TConstArrayView<int32>() : TConstArrayView<int32>(PingDependentBodies));
}

void FNetPhysFlowLodSpec::RunCrossing(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeLodOptions(Context, /*bProjectSetting*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	const FNetPhysBodyId Body = SpawnFloatingBody(NearX, 0.0);
	if (!WaitForScene(Pawn))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	Host.SetBodyLodFocal(Pawn, OwnerWorld, true);
	SettleAndJudgeStatuses();
	CheckPredicted(TEXT("LOD-05.1"), TEXT("the body before it moves, next to the focal pawn,"), Body, OwnerClient);

	/** 20 cm a frame straight away from the pawn: out of the full prediction distance within 7 frames and past the last zone boundary within 120. */
	const double SpeedCmPerSecond = 600.0;
	const double StepCm = SpeedCmPerSecond * Fixture.GetStepSeconds();
	const int32 StartFrame = StartDrift(Body, FVector(SpeedCmPerSecond, 0.0, 0.0), Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30);
	const int32 NumFramesMoving = 150;
	Fixture.TickPhysicsFrames(NumFramesMoving);
	Fixture.ResetStatusSummaries();
	Fixture.TickPhysicsFrames(30);
	CheckInterpolated(TEXT("LOD-05.2"), TEXT("the body at the end of its move, past every zone,"), Body, OwnerClient);

	/** The head is the owner's forward row of each frame: the place the owner showed the body at. Its correction is what a step moves it by beyond its own velocity. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	double MaxCorrectionCm = 0.0;
	double MaxCorrectionAtX = 0.0;
	double MaxBehindServerCm = 0.0;
	double MaxAheadOfServerCm = 0.0;
	int32 NumSteps = 0;
	for (int32 ServerFrame = StartFrame + 2; ServerFrame < LatestServerFrame; ++ServerFrame)
	{
		FNetPhysStateRow Row;
		FNetPhysStateRow NextRow;
		FNetPhysStateRow ServerRow;
		if (!Recorder.FindStateInPass(OwnerWorld, Body.Index, ServerFrame, 0, Row) || !Recorder.FindStateInPass(OwnerWorld, Body.Index, ServerFrame + 1, 0, NextRow) || !Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, ServerFrame, ENetPhysPass::Last, ServerRow))
		{
			continue;
		}
		++NumSteps;
		const double CorrectionCm = FVector::Dist(NextRow.Position - Row.Position, FVector(StepCm, 0.0, 0.0));
		if (CorrectionCm > MaxCorrectionCm)
		{
			MaxCorrectionCm = CorrectionCm;
			MaxCorrectionAtX = Row.Position.X;
		}
		MaxBehindServerCm = FMath::Max(MaxBehindServerCm, ServerRow.Position.X - Row.Position.X);
		MaxAheadOfServerCm = FMath::Max(MaxAheadOfServerCm, Row.Position.X - ServerRow.Position.X);
	}
	LogValue(TEXT("StepsJudged"), NumSteps);
	LogValue(TEXT("MaxHeadCorrectionCm"), MaxCorrectionCm);
	LogValue(TEXT("MaxHeadCorrectionAtX"), MaxCorrectionAtX);
	LogValue(TEXT("MaxBehindServerCm"), MaxBehindServerCm);
	LogValue(TEXT("MaxAheadOfServerCm"), MaxAheadOfServerCm);
	LogValue(TEXT("OwnerResims"), Recorder.NumResims(OwnerWorld));

	/** Judged: the first clean run measured a largest head correction of 3.585 cm and a largest distance behind the server of 174.3 cm; 1.5 times those. */
	const double MaxHeadCorrectionCeilingCm = 5.4;
	const double MaxBehindServerCeilingCm = 262.0;
	Check(TEXT("LOD-05.3"), NumSteps >= NumFramesMoving - 20 && MaxCorrectionCm <= MaxHeadCorrectionCeilingCm,
		FString::Printf(TEXT("over %d steps through every zone the owner corrects the body's head by at most %.3f cm in one step (at x = %.0f cm), beyond the %.0f cm its velocity moves it; ceiling %.2f cm"), NumSteps, MaxCorrectionCm, MaxCorrectionAtX, StepCm, MaxHeadCorrectionCeilingCm));
	Check(TEXT("LOD-05.4"), MaxBehindServerCm <= MaxBehindServerCeilingCm && MaxAheadOfServerCm <= ToleranceCm,
		FString::Printf(TEXT("the owner's head is at most %.3f cm behind and %.3f cm ahead of the server's body at the same server frame; ceiling %.1f cm behind, tolerance %.1f cm ahead"), MaxBehindServerCm, MaxAheadOfServerCm, MaxBehindServerCeilingCm, ToleranceCm));

	/** The body ends on PredictiveInterpolation, which corrects by the measured ping: its client rows differ between runs. */
	const int32 PingDependentBodies[] = { Body.Index };
	Recorder.AddRowsToHash(RecorderHash, StartFrame, PingDependentBodies);
}

void FNetPhysFlowLodSpec::RunComponentDecay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bEnable, bool bDynamic)
{
	using namespace UE::NetPhysics::Tests;

	/** The time scale each variant sets: the static one, or a dynamic one pinned by its own minimum and maximum so that it does not depend on how far the observer predicts. */
	const double TimeScale = bDynamic ? 0.6 : 0.5;
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.SimulationDecay.NetPhysicsComp.Enable"), bEnable ? TEXT("1") : TEXT("0") });
	Options.CVars.Add({ TEXT("np2.Resim.SimulationDecay.NetPhysicsComp.UseDynamic"), bDynamic ? TEXT("1") : TEXT("0") });
	if (bDynamic)
	{
		Options.CVars.Add({ TEXT("np2.Resim.SimulationDecay.NetPhysicsComp.ApplyAtRuntime"), TEXT("0") });
		Options.CVars.Add({ TEXT("np2.Resim.SimulationDecay.NetPhysicsComp.DynamicMin"), TEXT("0.6") });
		Options.CVars.Add({ TEXT("np2.Resim.SimulationDecay.NetPhysicsComp.DynamicMax"), TEXT("0.6") });
	}
	else
	{
		Options.CVars.Add({ TEXT("np2.Resim.SimulationDecay.NetPhysicsComp.ApplyAtRuntime"), TEXT("1") });
		Options.CVars.Add({ TEXT("np2.Resim.SimulationDecay.NetPhysicsComp.StaticTimeScale"), TEXT("0.5") });
	}
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	if (!WaitForScene(Pawn))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const TCHAR* ServerCheckId = bDynamic ? TEXT("LOD-06b.1") : TEXT("LOD-06a.1");
	const TCHAR* ResimCheckId = bDynamic ? TEXT("LOD-06b.2") : TEXT("LOD-06a.2");
	const TCHAR* ForwardCheckId = bDynamic ? TEXT("LOD-06b.3") : TEXT("LOD-06a.3");
	const TCHAR* OwnerCheckId = bDynamic ? TEXT("LOD-06b.4") : TEXT("LOD-06a.4");
	/** The pawn's linear damping takes a hundredth of a step's gravity at the speeds of the hop. */
	const double RatioTolerance = 0.03;

	/** A hop on the server: 2.4 s in the air, where gravity alone changes the velocity. The clients learn of it from the replicated movement. */
	const int32 HopFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	Host.AddBodyImpulse(Pawn, FNetPhysFixture::ServerWorldIndex, FVector(0.0, 0.0, 1200.0));
	Fixture.TickPhysicsFrames(110);
	const int32 FromFrame = HopFrame + 15;
	const int32 ToFrame = HopFrame + 60;

	const FStepRatios ServerRatios = MeasureFallRatios(FNetPhysFixture::ServerWorldIndex, Pawn, FromFrame, ToFrame, /*bResimSteps*/ false);
	const FStepRatios ObserverResimRatios = MeasureFallRatios(ObserverWorld, Pawn, FromFrame, ToFrame, /*bResimSteps*/ true);
	const FStepRatios ObserverForwardRatios = MeasureFallRatios(ObserverWorld, Pawn, FromFrame, ToFrame, /*bResimSteps*/ false);
	const FStepRatios OwnerForwardRatios = MeasureFallRatios(OwnerWorld, Pawn, FromFrame, ToFrame, /*bResimSteps*/ false);
	const FStepRatios OwnerResimRatios = MeasureFallRatios(OwnerWorld, Pawn, HopFrame, ToFrame, /*bResimSteps*/ true);
	LogValue(TEXT("ServerSteps"), ServerRatios.NumSteps);
	LogValue(TEXT("ObserverResimSteps"), ObserverResimRatios.NumSteps);
	LogValue(TEXT("ObserverResimRatioMin"), ObserverResimRatios.Min);
	LogValue(TEXT("ObserverResimRatioMax"), ObserverResimRatios.Max);
	LogValue(TEXT("ObserverForwardSteps"), ObserverForwardRatios.NumSteps);
	LogValue(TEXT("ObserverForwardRatioMin"), ObserverForwardRatios.Min);
	LogValue(TEXT("ObserverForwardRatioMax"), ObserverForwardRatios.Max);
	LogValue(TEXT("OwnerForwardSteps"), OwnerForwardRatios.NumSteps);
	LogValue(TEXT("OwnerResimSteps"), OwnerResimRatios.NumSteps);
	LogValue(TEXT("ObserverResims"), Recorder.NumResims(ObserverWorld));
	LogValue(TEXT("OwnerResims"), Recorder.NumResims(OwnerWorld));

	Check(ServerCheckId, ServerRatios.NumSteps >= 30 && ServerRatios.IsWithin(1.0, RatioTolerance),
		FString::Printf(TEXT("on the server the pawn's velocity changes by %.3f to %.3f of gravity's step over %d airborne steps, expected 1: the server does not decay"), ServerRatios.Min, ServerRatios.Max, ServerRatios.NumSteps));
	Check(ResimCheckId, ObserverResimRatios.NumSteps >= 10 && ObserverResimRatios.IsWithin(TimeScale, RatioTolerance),
		FString::Printf(TEXT("on the observer, where the pawn is a simulated proxy, its velocity changes by %.3f to %.3f of gravity's step over %d airborne resimulated steps, expected the time scale %.2f"), ObserverResimRatios.Min, ObserverResimRatios.Max, ObserverResimRatios.NumSteps, TimeScale));
	/** At runtime the decay uses the static time scale and only with the runtime switch, which the dynamic variant leaves off. */
	const double ForwardTimeScale = bDynamic ? 1.0 : TimeScale;
	Check(ForwardCheckId, ObserverForwardRatios.NumSteps >= 5 && ObserverForwardRatios.IsWithin(ForwardTimeScale, RatioTolerance),
		FString::Printf(TEXT("on the observer the pawn's velocity changes by %.3f to %.3f of gravity's step over %d airborne forward steps, expected %.2f"), ObserverForwardRatios.Min, ObserverForwardRatios.Max, ObserverForwardRatios.NumSteps, ForwardTimeScale));
	const bool bOwnerResimsFree = OwnerResimRatios.NumSteps == 0 || OwnerResimRatios.IsWithin(1.0, RatioTolerance);
	Check(OwnerCheckId, OwnerForwardRatios.NumSteps >= 30 && OwnerForwardRatios.IsWithin(1.0, RatioTolerance) && bOwnerResimsFree,
		FString::Printf(TEXT("on the owner, which controls the pawn, its velocity changes by %.3f to %.3f of gravity's step over %d forward steps and %.3f to %.3f over %d resimulated steps, expected 1: nothing is registered for a locally controlled component"),
			OwnerForwardRatios.Min, OwnerForwardRatios.Max, OwnerForwardRatios.NumSteps, OwnerResimRatios.Min, OwnerResimRatios.Max, OwnerResimRatios.NumSteps));

	if (bEnable && !bDynamic)
	{
		/** The console variable turned off: the component removes what it registered, and the next hop is not decayed. */
		Fixture.GetSettings().SetInt(TEXT("np2.Resim.SimulationDecay.NetPhysicsComp.Enable"), 0);
		Fixture.TickPhysicsFrames(30);
		const int32 SecondHopFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
		Host.AddBodyImpulse(Pawn, FNetPhysFixture::ServerWorldIndex, FVector(0.0, 0.0, 1200.0));
		Fixture.TickPhysicsFrames(110);
		const FStepRatios AfterResimRatios = MeasureFallRatios(ObserverWorld, Pawn, SecondHopFrame + 15, SecondHopFrame + 60, /*bResimSteps*/ true);
		const FStepRatios AfterForwardRatios = MeasureFallRatios(ObserverWorld, Pawn, SecondHopFrame + 15, SecondHopFrame + 60, /*bResimSteps*/ false);
		LogValue(TEXT("AfterOffObserverForwardSteps"), AfterForwardRatios.NumSteps);
		LogValue(TEXT("AfterOffObserverResimSteps"), AfterResimRatios.NumSteps);
		const bool bResimsFree = AfterResimRatios.NumSteps == 0 || AfterResimRatios.IsWithin(1.0, RatioTolerance);
		Check(TEXT("LOD-06a.5"), AfterForwardRatios.NumSteps >= 30 && AfterForwardRatios.IsWithin(1.0, RatioTolerance) && bResimsFree,
			FString::Printf(TEXT("with the console variable turned off again the observer's pawn changes velocity by %.3f to %.3f of gravity's step over %d forward steps and %.3f to %.3f over %d resimulated steps, expected 1"),
				AfterForwardRatios.Min, AfterForwardRatios.Max, AfterForwardRatios.NumSteps, AfterResimRatios.Min, AfterResimRatios.Max, AfterResimRatios.NumSteps));
	}

	Recorder.AddRowsToHash(RecorderHash, HopFrame);
}

void FNetPhysFlowLodSpec::RunLodDecay(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeLodOptions(Context, /*bProjectSetting*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	const double SpeedCmPerSecond = 90.0;
	const FNetPhysBodyId Body = SpawnFloatingBody(DecayX, -150.0);
	if (!WaitForScene(Pawn))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	Host.SetBodyLodFocal(Pawn, OwnerWorld, true);
	Fixture.TickPhysicsFrames(30);
	const int32 StartFrame = StartDrift(Body, FVector(0.0, SpeedCmPerSecond, 0.0), Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 30);
	Fixture.TickPhysicsFrames(75);

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	Fixture.ResetStatusSummaries();
	const int32 NumOwnerResimsBefore = Recorder.NumResims(OwnerWorld);
	const int32 FirstJudgedFrame = Fixture.GetUpcomingServerFrame(OwnerWorld);
	const int32 NumFramesJudged = 45;
	Fixture.TickPhysicsFrames(NumFramesJudged);
	const int32 NumOwnerResims = Recorder.NumResims(OwnerWorld) - NumOwnerResimsBefore;
	LogValue(TEXT("OwnerResimsInJudgedFrames"), NumOwnerResims);
	LogValue(TEXT("OwnerResimsBeforeJudgedFrames"), NumOwnerResimsBefore);
	CheckPredicted(TEXT("LOD-06c.1"), TEXT("the body in the decayed part of the transition"), Body, OwnerClient);

	/** Each resimulation: what the LOD set from the body's distance and the frames predicted, against what a resimulated step moves the body of what its velocity would. */
	const double StepCm = SpeedCmPerSecond * Fixture.GetStepSeconds();
	int32 NumResimsJudged = 0;
	int32 NumResimsScaledAsSet = 0;
	double MaxScaleDifference = 0.0;
	double ExpectedScaleSum = 0.0;
	double AlignedFramesSum = 0.0;
	for (int32 ResimIndex = NumOwnerResimsBefore; ResimIndex < Recorder.NumResims(OwnerWorld); ++ResimIndex)
	{
		const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, ResimIndex);
		if (Resim.HeadLocalFrame == INDEX_NONE)
		{
			continue;
		}
		const int32 NumFrames = Resim.HeadLocalFrame - Resim.StartLocalFrame;
		FNetPhysStateRow PawnRow;
		FNetPhysStateRow StartRow;
		if (!Recorder.FindStateInPass(OwnerWorld, Pawn.Index, Resim.StartServerFrame, ResimIndex + 1, PawnRow) || !Recorder.FindStateInPass(OwnerWorld, Body.Index, Resim.StartServerFrame, ResimIndex + 1, StartRow))
		{
			continue;
		}
		FStepRatios Ratios;
		for (int32 FrameIndex = 0; FrameIndex + 1 < NumFrames; ++FrameIndex)
		{
			FNetPhysStateRow Row;
			FNetPhysStateRow NextRow;
			if (Recorder.FindStateInPass(OwnerWorld, Body.Index, Resim.StartServerFrame + FrameIndex, ResimIndex + 1, Row) && Recorder.FindStateInPass(OwnerWorld, Body.Index, Resim.StartServerFrame + FrameIndex + 1, ResimIndex + 1, NextRow))
			{
				Ratios.Add((NextRow.Position.Y - Row.Position.Y) / StepCm);
			}
		}
		/** The LOD measures from where the body is when the resimulation is asked for: its forward row of the frame the resimulation ends on. */
		FNetPhysStateRow HeadRow;
		const bool bHasHeadRow = Recorder.FindStateInPass(OwnerWorld, Body.Index, Resim.StartServerFrame + NumFrames - 1, 0, HeadRow);
		const double CentreDistanceCm = FVector::Dist(bHasHeadRow ? HeadRow.Position : StartRow.Position, PawnRow.Position);
		const double AlignedSeconds = FMath::Max(CentreDistanceCm - FullPredictionCentreDistance, 0.0) * SecondsPerCm;
		const double ExpectedScale = FMath::Clamp(1.0 - AlignedSeconds / (NumFrames * Fixture.GetStepSeconds()), 0.0, 1.0);
		++NumResimsJudged;
		ExpectedScaleSum += ExpectedScale;
		AlignedFramesSum += AlignedSeconds / Fixture.GetStepSeconds();
		const double ScaleDifference = FMath::Max(FMath::Abs(Ratios.Min - ExpectedScale), FMath::Abs(Ratios.Max - ExpectedScale));
		MaxScaleDifference = FMath::Max(MaxScaleDifference, ScaleDifference);
		NumResimsScaledAsSet += (Ratios.NumSteps >= NumFrames - 1 && ScaleDifference <= 0.02) ? 1 : 0;
	}
	const double MeanExpectedScale = NumResimsJudged > 0 ? ExpectedScaleSum / NumResimsJudged : 0.0;
	const double MeanAlignedFrames = NumResimsJudged > 0 ? AlignedFramesSum / NumResimsJudged : 0.0;
	LogValue(TEXT("ResimsJudged"), NumResimsJudged);
	LogValue(TEXT("ResimsScaledAsSet"), NumResimsScaledAsSet);
	LogValue(TEXT("MaxScaleDifference"), MaxScaleDifference);
	LogValue(TEXT("MeanExpectedScale"), MeanExpectedScale);
	LogValue(TEXT("MeanAlignedFrames"), MeanAlignedFrames);
	Check(TEXT("LOD-06c.2"), NumResimsJudged >= NumFramesJudged - 5 && NumResimsScaledAsSet == NumResimsJudged && MeanExpectedScale > 0.5 && MeanExpectedScale < 0.9,
		FString::Printf(TEXT("in %d of %d resimulations every step moves the body by the share of its velocity that the LOD's alignment over the predicted time gives (mean %.3f), within 0.02; largest difference %.4f"), NumResimsScaledAsSet, NumResimsJudged, MeanExpectedScale, MaxScaleDifference));

	int32 NumFramesCompared = 0;
	const double LagFrames = MeasureLagFrames(Body, SpeedCmPerSecond, NumFramesJudged - 10, NumFramesCompared);
	LogValue(TEXT("LagFrames"), LagFrames);
	Check(TEXT("LOD-06c.3"), NumFramesCompared > 0 && FMath::Abs(LagFrames - MeanAlignedFrames) <= 1.0,
		FString::Printf(TEXT("the owner shows the body %.2f frames behind the server's at the same server frame, expected the LOD's alignment of %.2f frames within one frame"), LagFrames, MeanAlignedFrames));

	/** Characterization: in this part of the transition a resimulation is requested on every step, with no error to correct. */
	Check(TEXT("LOD-06c.4"), NumOwnerResims == NumFramesJudged, FString::Printf(TEXT("the owner resimulated %d times in %d frames with nothing diverging, pinned at once a frame"), NumOwnerResims, NumFramesJudged));

	/** In the observer's world, which has no focal particle, the body runs PredictiveInterpolation: rows that differ between runs. */
	const int32 PingDependentBodies[] = { Body.Index };
	Recorder.AddRowsToHash(RecorderHash, FirstJudgedFrame, PingDependentBodies);
	AddOwnerRowsToHash(Body, NumFramesJudged - 10);
}

void FNetPhysFlowLodSpec::RunTwoFocal(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, bool bFarFirst)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeLodOptions(Context, /*bProjectSetting*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	/** Two focal bodies 40 m apart, as two local players would be; one probe 200 cm from the near one, inside its resimulation distance, and one 250 cm from it, inside its full prediction distance only. */
	const FNetPhysBodyId NearFocal = SpawnRestingBody(0.0);
	const FNetPhysBodyId FarFocal = SpawnRestingBody(-FarX);
	const FNetPhysBodyId InnerProbe = SpawnRestingBody(200.0);
	FNetPhysBodyParams OuterProbeParams;
	OuterProbeParams.Location = FVector(0.0, NearX, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId OuterProbe = Host.SpawnBody(OuterProbeParams);
	if (!WaitForScene(FNetPhysBodyId()))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

	/** With one focal particle both probes are predicted. */
	Host.SetBodyLodFocal(NearFocal, OwnerWorld, true);
	SettleAndJudgeStatuses();
	const TCHAR* OneFocalCheckId = bFarFirst ? TEXT("LOD-07a.1") : TEXT("LOD-07b.1");
	CheckPredicted(OneFocalCheckId, TEXT("with one focal body, the probe 200 cm from it"), InnerProbe, OwnerClient);
	CheckPredicted(OneFocalCheckId, TEXT("with one focal body, the probe 250 cm from it"), OuterProbe, OwnerClient);

	if (bFarFirst)
	{
		Host.SetBodyLodFocal(NearFocal, OwnerWorld, false);
		Fixture.TickPhysicsFrames(5);
		Host.SetBodyLodFocal(FarFocal, OwnerWorld, true);
		Fixture.TickPhysicsFrames(5);
		Host.SetBodyLodFocal(NearFocal, OwnerWorld, true);
	}
	else
	{
		Host.SetBodyLodFocal(FarFocal, OwnerWorld, true);
	}
	SettleAndJudgeStatuses();

	/** The nearer focal particle decides whatever the order they are visited in, so both probes next to the near one stay predicted. */
	if (bFarFirst)
	{
		CheckPredicted(TEXT("LOD-07a.2"), TEXT("with the far focal body registered first, the probe 200 cm from the near one"), InnerProbe, OwnerClient);
		CheckPredicted(TEXT("LOD-07a.2"), TEXT("with the far focal body registered first, the probe 250 cm from the near one"), OuterProbe, OwnerClient);
	}
	else
	{
		CheckPredicted(TEXT("LOD-07b.2"), TEXT("with the near focal body registered first, the probe 200 cm from it"), InnerProbe, OwnerClient);
		CheckPredicted(TEXT("LOD-07b.2"), TEXT("with the near focal body registered first, the probe 250 cm from it"), OuterProbe, OwnerClient);
	}
	const TCHAR* FocalCheckId = bFarFirst ? TEXT("LOD-07a.3") : TEXT("LOD-07b.3");
	CheckPredicted(FocalCheckId, TEXT("the near focal body"), NearFocal, OwnerClient);
	CheckPredicted(FocalCheckId, TEXT("the far focal body"), FarFocal, OwnerClient);

	const int32 PingDependentBodies[] = { InnerProbe.Index, OuterProbe.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex), PingDependentBodies);
}

void FNetPhysFlowLodSpec::RunFocalDestroyed(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeLodOptions(Context, /*bProjectSetting*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Focal = SpawnRestingBody(0.0);
	const FNetPhysBodyId Near = SpawnRestingBody(NearX);
	const FNetPhysBodyId Far = SpawnRestingBody(FarX);
	if (!WaitForScene(FNetPhysBodyId()))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	Host.SetBodyLodFocal(Focal, OwnerWorld, true);
	SettleAndJudgeStatuses();
	CheckPredicted(TEXT("LOD-07c.1"), TEXT("before the focal body is destroyed, the body near it"), Near, OwnerClient);
	CheckInterpolated(TEXT("LOD-07c.1"), TEXT("before the focal body is destroyed, the body far from it"), Far, OwnerClient);

	Host.DestroyBody(Focal);
	const bool bGone = Fixture.TickUntil([this, Focal, OwnerWorld]() { return !Fixture.GetHost().DoesBodyExist(Focal, OwnerWorld); }, 60);
	Check(TEXT("LOD-07c.2"), bGone, TEXT("the focal body is gone from the owner's world within 60 frames of its destruction on the server"));
	/** The solver keeps a destroyed body's particle for the length of the rewind history, 32 frames here, and it stays a focal particle that long. */
	Fixture.TickPhysicsFrames(40);
	SettleAndJudgeStatuses();

	/** No focal particle is left, so the world is back to what LOD-01b pins: every target interpolated. */
	CheckInterpolated(TEXT("LOD-07c.3"), TEXT("after the focal body was destroyed, the body that was near it"), Near, OwnerClient);
	CheckInterpolated(TEXT("LOD-07c.3"), TEXT("after the focal body was destroyed, the body far from it"), Far, OwnerClient);
	const double NearErrorCm = MeasureOwnerErrorNow(Near);
	Check(TEXT("LOD-07c.4"), NearErrorCm <= ToleranceCm, FString::Printf(TEXT("the body that was near is %.3f cm from the server's on the owner; tolerance %.1f cm"), NearErrorCm, ToleranceCm));

	const int32 PingDependentBodies[] = { Near.Index, Far.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex), PingDependentBodies);
}

void FNetPhysFlowLodSpec::RunPossession(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	if (!Fixture.SetUp(*this, MakeLodOptions(Context, /*bProjectSetting*/ true)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	const FNetPhysBodyId Near = SpawnRestingBody(NearX);
	if (!WaitForScene(Pawn))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	Host.AddBodyLodFocalSettings(Pawn, OwnerWorld);
	Host.AddBodyLodFocalSettings(Pawn, ObserverWorld);
	SettleAndJudgeStatuses();
	CheckPredicted(TEXT("LOD-07d.1"), TEXT("while client 0 has the pawn, the body near it"), Near, OwnerClient);
	CheckInterpolated(TEXT("LOD-07d.1"), TEXT("while client 0 has the pawn, the body near it"), Near, ObserverClient);

	Host.PossessPawn(Pawn, ObserverClient);
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	Check(TEXT("LOD-07d.2"), bControlled, TEXT("client 1 controls the pawn locally within 120 engine frames of the possession"));
	Fixture.TickPhysicsFrames(30);
	SettleAndJudgeStatuses();

	/** The focus follows the possession: the zones are around the pawn in the world that controls it now, and gone from the world that did. */
	CheckPredicted(TEXT("LOD-07d.3"), TEXT("after client 1 took the pawn, the body near it"), Near, ObserverClient);
	CheckPredicted(TEXT("LOD-07d.3"), TEXT("after client 1 took the pawn, the pawn"), Pawn, ObserverClient);
	CheckInterpolated(TEXT("LOD-07d.4"), TEXT("after client 1 took the pawn, the body near it"), Near, OwnerClient);
	CheckInterpolated(TEXT("LOD-07d.4"), TEXT("after client 1 took the pawn, the pawn"), Pawn, OwnerClient);

	const int32 PingDependentBodies[] = { Pawn.Index, Near.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex), PingDependentBodies);
}

void FNetPhysFlowLodSpec::RunSwitch(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, ELodSwitch Switch)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeLodOptions(Context, Switch == ELodSwitch::ProjectOnVariableOff);
	const TCHAR* VariableValue = Switch == ELodSwitch::ProjectOnVariableOff ? TEXT("-1") : (Switch == ELodSwitch::ProjectOffVariableOn ? TEXT("1") : TEXT("0"));
	Options.CVars.Add({ TEXT("p.ReplicationLOD.OverrideEnabled"), VariableValue });
	if (!Fixture.SetUp(*this, Options))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	const FNetPhysBodyId Near = SpawnRestingBody(NearX);
	const FNetPhysBodyId Far = SpawnRestingBody(FarX);
	if (!WaitForScene(Pawn))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
	/** The pawn is focal in both client worlds, so a far body tells whether the LOD of a world is on: interpolated when it is, on Resimulation when it is not. */
	Host.SetBodyLodFocal(Pawn, OwnerWorld, true);
	Host.SetBodyLodFocal(Pawn, ObserverWorld, true);

	IPhysicsReplicationLOD* OwnerLod = nullptr;
	if (const UWorld* World = Fixture.GetClientWorld(OwnerClient))
	{
		FPhysScene* PhysScene = World->GetPhysicsScene();
		OwnerLod = PhysScene ? PhysScene->GetPhysicsReplicationLOD() : nullptr;
	}
	if (!Check(TEXT("Setup.Lod"), OwnerLod != nullptr, TEXT("the owner's physics scene has a replication LOD")))
	{
		return;
	}
	CA_ASSUME(OwnerLod != nullptr);

	if (Switch == ELodSwitch::ProjectOnVariableOff)
	{
		SettleAndJudgeStatuses();
		Check(TEXT("LOD-08a.1"), !OwnerLod->IsEnabled(), TEXT("the LOD reads as off with the project setting on and the console variable at -1"));
		CheckPredicted(TEXT("LOD-08a.2"), TEXT("the far body"), Far, OwnerClient);
		CheckPredicted(TEXT("LOD-08a.2"), TEXT("the near body"), Near, OwnerClient);
		Fixture.GetRecorder().AddRowsToHash(RecorderHash, Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex));
		return;
	}

	const int32 PingDependentBodies[] = { Pawn.Index, Near.Index, Far.Index };
	if (Switch == ELodSwitch::ProjectOffVariableOn)
	{
		SettleAndJudgeStatuses();
		Check(TEXT("LOD-08b.1"), OwnerLod->IsEnabled(), TEXT("the LOD reads as on with the project setting off and the console variable at 1"));
		CheckInterpolated(TEXT("LOD-08b.2"), TEXT("the far body"), Far, OwnerClient);
		CheckPredicted(TEXT("LOD-08b.2"), TEXT("the near body"), Near, OwnerClient);
		Fixture.GetRecorder().AddRowsToHash(RecorderHash, Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex), PingDependentBodies);
		return;
	}

	/** Off by project setting and console variable until the scene's LOD is told otherwise, in the owner's world alone. */
	SettleAndJudgeStatuses();
	Check(TEXT("LOD-08c.1"), !OwnerLod->IsEnabled(), TEXT("the LOD reads as off with the project setting off and the console variable at 0"));
	CheckPredicted(TEXT("LOD-08c.1"), TEXT("before the LOD is turned on, the far body"), Far, OwnerClient);
	OwnerLod->SetEnabled(true);
	SettleAndJudgeStatuses();
	Check(TEXT("LOD-08c.2"), OwnerLod->IsEnabled(), TEXT("the LOD reads as on after it was turned on through the scene"));
	CheckInterpolated(TEXT("LOD-08c.2"), TEXT("after the LOD was turned on in the owner's world, the far body"), Far, OwnerClient);
	CheckPredicted(TEXT("LOD-08c.2"), TEXT("after the LOD was turned on in the owner's world, the near body"), Near, OwnerClient);
	CheckPredicted(TEXT("LOD-08c.3"), TEXT("in the observer's world, where nothing turned the LOD on, the far body"), Far, ObserverClient);

	/** The console variable at -1 wins over the scene too. */
	Fixture.GetSettings().SetInt(TEXT("p.ReplicationLOD.OverrideEnabled"), -1);
	SettleAndJudgeStatuses();
	Check(TEXT("LOD-08c.4"), !OwnerLod->IsEnabled(), TEXT("the LOD reads as off with the console variable at -1 after it was turned on through the scene"));
	CheckPredicted(TEXT("LOD-08c.4"), TEXT("with the console variable at -1, the far body"), Far, OwnerClient);
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex), PingDependentBodies);
}

void FNetPhysFlowLodSpec::RunCustomLod(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context)
{
	using namespace UE::NetPhysics::Tests;

	/** The factory is read when a physics scene is created, so it is in place before the worlds are made and put back after they are gone. */
	const TSharedPtr<IPhysicsReplicationFactory> PreviousFactory = FPhysScene_Chaos::PhysicsReplicationFactory;
	const TSharedRef<UE::NetPhysics::Tests::Private::FNetPhysTestLodFactory> Factory = MakeShared<UE::NetPhysics::Tests::Private::FNetPhysTestLodFactory>(PreviousFactory);
	FPhysScene_Chaos::PhysicsReplicationFactory = Factory;
	ON_SCOPE_EXIT
	{
		Fixture.TearDown();
		FPhysScene_Chaos::PhysicsReplicationFactory = PreviousFactory;
	};

	/** The engine's own LOD would be off: what the bodies do is the custom object's answer. */
	if (!Fixture.SetUp(*this, MakeLodOptions(Context, /*bProjectSetting*/ false)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
	const FNetPhysBodyId Near = SpawnRestingBody(NearX);
	if (!WaitForScene(Pawn))
	{
		return;
	}
	const int32 NumQueriesBefore = Factory->GetNumQueries();
	SettleAndJudgeStatuses();
	const int32 NumQueries = Factory->GetNumQueries() - NumQueriesBefore;
	LogValue(TEXT("LodsCreated"), Factory->GetNumCreated());
	LogValue(TEXT("LodQueriesIn60Frames"), NumQueries);

	Check(TEXT("LOD-08d.1"), Factory->GetNumCreated() >= Fixture.NumWorlds(), FString::Printf(TEXT("the factory was asked for the LOD of %d physics scenes, expected at least one per world of the fixture: %d"), Factory->GetNumCreated(), Fixture.NumWorlds()));
	Check(TEXT("LOD-08d.2"), NumQueries > 0, FString::Printf(TEXT("physics replication asked the custom LOD %d times in 60 frames, expected it to be asked"), NumQueries));
	/** The custom LOD answers every query with an alignment beyond any prediction, which is the outer zone. */
	CheckInterpolated(TEXT("LOD-08d.3"), TEXT("the body near the pawn"), Near, OwnerClient);
	CheckInterpolated(TEXT("LOD-08d.3"), TEXT("the pawn"), Pawn, OwnerClient);
	CheckInterpolated(TEXT("LOD-08d.3"), TEXT("the body near the pawn"), Near, ObserverClient);

	const int32 PingDependentBodies[] = { Pawn.Index, Near.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex), PingDependentBodies);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
