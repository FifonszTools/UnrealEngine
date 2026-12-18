// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/PhysicsInterfaceUtils.h"
#include "PhysicsReplication.h"
#include "Templates/SharedPointer.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private
{
	/** What the replication objects of MOD-12's factory were asked to do. */
	struct FNetPhysReplicationCounts
	{
		int32 NumCreated = 0;
		int32 NumTargets = 0;
	};

	/** The stock physics replication with a counter on the targets it is given: what a game's own subclass would be at the least. */
	class FNetPhysCountingReplication : public FPhysicsReplication
	{
	public:
		FNetPhysCountingReplication(FPhysScene* PhysScene, const TSharedRef<FNetPhysReplicationCounts>& InCounts)
			: FPhysicsReplication(PhysScene)
			, Counts(InCounts)
		{
			++Counts->NumCreated;
		}

		virtual void SetReplicatedTarget(UPrimitiveComponent* Component, FName BoneName, const FRigidBodyState& ReplicatedTarget, int32 ServerFrame) override
		{
			++Counts->NumTargets;
			FPhysicsReplication::SetReplicatedTarget(Component, BoneName, ReplicatedTarget, ServerFrame);
		}

	private:
		const TSharedRef<FNetPhysReplicationCounts> Counts;
	};

	class FNetPhysCountingReplicationFactory : public IPhysicsReplicationFactory
	{
	public:
		explicit FNetPhysCountingReplicationFactory(const TSharedRef<FNetPhysReplicationCounts>& InCounts)
			: Counts(InCounts)
		{
		}

		virtual ~FNetPhysCountingReplicationFactory() = default;

		virtual TUniquePtr<IPhysicsReplication> CreatePhysicsReplication(FPhysScene* OwningPhysScene) override
		{
			return MakeUnique<FNetPhysCountingReplication>(OwningPhysScene, Counts);
		}

	private:
		const TSharedRef<FNetPhysReplicationCounts> Counts;
	};
}

/** Flow.Modes, second file: modes switched at runtime, modes that differ between machines, the fallbacks of Resimulation and what each mode does around a resimulation. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowModesMoreSpec, "Flow.Modes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up with a floor; false when the fixture could not run the case. */
	bool SetUpWithFloor(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options);
	/** Ticks until the clients are synced and have every body, then NumFrames server steps more. */
	bool TickUntilReady(int32 NumFrames);
	void SetModeEverywhere(UE::NetPhysics::Tests::FNetPhysBodyId Body, EPhysicsReplicationMode Mode);
	UE::NetPhysics::Tests::FNetPhysBodyParams MakeRestingBodyParams(EPhysicsReplicationMode Mode, double Y);
	/** One world's distance from the server's position of a body, at the same server frames, over the last frames both recorded; a huge value without a frame in common. */
	double MeasureErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex) const;
	int32 CountOwnerResims() const;
	static const TCHAR* GetModeName(EPhysicsReplicationMode Mode);

	/** A Resimulation body whose server copy is switched to Default and back: the scenario of MOD-02b's server half and of MOD-04a. */
	void RunServerStopsStamping(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix);
	/** MOD-04b with the frames the override leaves of the rewind history; its control leaves the history alone. */
	void RunTargetOlderThanHistory(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 ClampedFrames);
	/** MOD-04e: an owner that stood still for 40 frames, with the fallback for a client behind the server as given. */
	void RunClientBehindServer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, bool bInterpolateWhenBehind);
	/** MOD-05: where a PredictiveInterpolation body displaced 30 cm on the owner is on the first step after a resimulation, with a console variable set as given. Negative when the fixture could not run it. */
	double MeasureInterpolatedBodyAfterResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CVarName, const TCHAR* CVarValue);
	/** Frames until a body of Mode moved LargeCm and one moved SmallCm on the owner are back within the tolerance of the server; false when the fixture could not run it. */
	bool MeasureFramesToConverge(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, EPhysicsReplicationMode Mode, const TCHAR* CVarName, const TCHAR* CVarValue, double LargeCm, double SmallCm, int32& OutLargeFrames, int32& OutSmallFrames);
	/** The first frame at or after FromServerFrame on which the owner's last belief of the body is within the tolerance of the server's, as frames after FromServerFrame; MaxFrames without one. */
	int32 CountFramesToConverge(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32 MaxFrames) const;
	/** MOD-12's scenario, run while the counting factory is installed. */
	void RunWithCustomReplication(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TSharedRef<UE::NetPhysics::Tests::Private::FNetPhysReplicationCounts>& Counts);

	static constexpr int32 OwnerClient = 0;
	static constexpr int32 ObserverClient = 1;
	static constexpr double DisplacementCm = 50.0;
	static constexpr double ToleranceCm = 2.0;
	static constexpr int32 NumFramesToConverge = 90;
	/** Frames a snap may take to show in the rows: 1 in the first clean run, times 1.5. */
	static constexpr int32 MaxSnapFrames = 2;
	/** How far an interpolated body may trail a server body that slides at up to about 7 m/s: 180.7 cm in the first clean run, times 1.5. */
	static constexpr double MaxInterpolationLagCm = 271.0;
	/** How far off the server's path an interpolated body is put back after a resimulation, one step after it was moved 30 cm: 11.67 cm in the first clean run, divided by 1.5. */
	static constexpr double MinPutBackCm = 7.5;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowModesMoreSpec)

void FNetPhysFlowModesMoreSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachHostAndDriver([this](const FNetPhysCaseContext& Context)
	{
		const ENetPhysHostCapability Needs = ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody;

		Case(TEXT("MOD-02 Mode switched at runtime on every machine, each pair"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const EPhysicsReplicationMode Modes[] = { EPhysicsReplicationMode::Default, EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Resimulation, EPhysicsReplicationMode::None };

			struct FPair
			{
				EPhysicsReplicationMode From = EPhysicsReplicationMode::Default;
				EPhysicsReplicationMode To = EPhysicsReplicationMode::Default;
				FNetPhysBodyId Body;
			};
			TArray<FPair> Pairs;
			for (const EPhysicsReplicationMode From : Modes)
			{
				for (const EPhysicsReplicationMode To : Modes)
				{
					if (From != To)
					{
						FPair& Pair = Pairs.AddDefaulted_GetRef();
						Pair.From = From;
						Pair.To = To;
						Pair.Body = Host.SpawnBody(MakeRestingBodyParams(From, -2200.0 + 400.0 * (Pairs.Num() - 1)));
					}
				}
			}
			if (!TickUntilReady(30))
			{
				return;
			}
			for (int32 PairIndex = 0; PairIndex < Pairs.Num(); ++PairIndex)
			{
				SetModeEverywhere(Pairs[PairIndex].Body, Pairs[PairIndex].To);
			}
			Fixture.TickPhysicsFrames(30);
			Fixture.ResetStatusSummaries();

			/** The bodies no resimulation is for are moved first, so a resimulation in their window is not theirs to have. */
			const int32 FirstDisplaceFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
			const int32 NumResimsAtStart = CountOwnerResims();
			for (int32 PairIndex = 0; PairIndex < Pairs.Num(); ++PairIndex)
			{
				if (Pairs[PairIndex].To != EPhysicsReplicationMode::Resimulation)
				{
					Fixture.DisplaceOnClient(Pairs[PairIndex].Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
				}
			}
			Fixture.TickPhysicsFrames(NumFramesToConverge);
			const int32 NumResimsForOtherModes = CountOwnerResims() - NumResimsAtStart;
			for (int32 PairIndex = 0; PairIndex < Pairs.Num(); ++PairIndex)
			{
				if (Pairs[PairIndex].To == EPhysicsReplicationMode::Resimulation)
				{
					Fixture.DisplaceOnClient(Pairs[PairIndex].Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
				}
			}
			Fixture.TickPhysicsFrames(NumFramesToConverge);
			const int32 NumResimsForResimulation = CountOwnerResims() - NumResimsAtStart - NumResimsForOtherModes;

			TArray<int32> PingDependentBodies;
			for (int32 PairIndex = 0; PairIndex < Pairs.Num(); ++PairIndex)
			{
				const FPair& Pair = Pairs[PairIndex];
				const FString PairName = FString::Printf(TEXT("%sTo%s"), GetModeName(Pair.From), GetModeName(Pair.To));
				const double ErrorCm = MeasureErrorNow(Pair.Body, FNetPhysFixture::GetClientWorldIndex(OwnerClient));
				LogValue(*FString::Printf(TEXT("OwnerErrorCm.%s"), *PairName), ErrorCm);
				if (Pair.To == EPhysicsReplicationMode::None)
				{
					Check(*FString::Printf(TEXT("MOD-02.1.%s"), *PairName), FMath::Abs(ErrorCm - DisplacementCm) <= ToleranceCm,
						FString::Printf(TEXT("the body switched from %s to None is still %.3f cm from the server's on the owner, expected the %.0f cm it was moved within %.1f cm"), GetModeName(Pair.From), ErrorCm, DisplacementCm, ToleranceCm));
				}
				else
				{
					Check(*FString::Printf(TEXT("MOD-02.1.%s"), *PairName), ErrorCm <= ToleranceCm,
						FString::Printf(TEXT("the body switched from %s to %s is %.3f cm from the server's on the owner %d frames after it was moved %.0f cm; tolerance %.1f cm"), GetModeName(Pair.From), GetModeName(Pair.To), ErrorCm, NumFramesToConverge, DisplacementCm, ToleranceCm));
					const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Pair.Body, OwnerClient);
					Check(*FString::Printf(TEXT("MOD-02.2.%s"), *PairName), Summary.NumPollsWithTarget > 0 && Summary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(Pair.To),
						FString::Printf(TEXT("the body switched from %s to %s had the new mode as its effective mode on the owner whenever it had a target (%d frames with a target, modes seen 0x%x)"), GetModeName(Pair.From), GetModeName(Pair.To), Summary.NumPollsWithTarget, Summary.EffectiveModesSeen));
				}
				/** Default and PredictiveInterpolation correct by the measured ping, before or after the switch. */
				const bool bFromPingDependent = Pair.From == EPhysicsReplicationMode::Default || Pair.From == EPhysicsReplicationMode::PredictiveInterpolation;
				const bool bToPingDependent = Pair.To == EPhysicsReplicationMode::Default || Pair.To == EPhysicsReplicationMode::PredictiveInterpolation;
				if (bFromPingDependent || bToPingDependent)
				{
					PingDependentBodies.Add(Pair.Body.Index);
				}
			}

			LogValue(TEXT("ResimsForOtherModes"), NumResimsForOtherModes);
			LogValue(TEXT("ResimsForResimulation"), NumResimsForResimulation);
			Check(TEXT("MOD-02.3"), NumResimsForOtherModes == 0 && NumResimsForResimulation >= 1,
				FString::Printf(TEXT("the owner resimulated %d times while only bodies switched away from or never in Resimulation were displaced (none expected) and %d times for the bodies switched to Resimulation (at least once expected)"), NumResimsForOtherModes, NumResimsForResimulation));

			Fixture.GetRecorder().AddRowsToHash(RecorderHash, FirstDisplaceFrame, PingDependentBodies);
		}, Needs);

		Case(TEXT("MOD-02a Switching to Resimulation starts rewind capture"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysBodyId Body = Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::PredictiveInterpolation, 0.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			const UWorld* OwnerWorld = Fixture.GetClientWorld(OwnerClient);
			const UWorld* ObserverWorld = Fixture.GetClientWorld(ObserverClient);
			const bool bCaptureBefore = FNetPhysFixture::HasRewindData(OwnerWorld) || FNetPhysFixture::HasRewindData(ObserverWorld);
			Check(TEXT("MOD-02a.1"), !bCaptureBefore, FString::Printf(TEXT("a client captured rewind history (%d) with only a PredictiveInterpolation body in the world, none expected"), bCaptureBefore ? 1 : 0));

			SetModeEverywhere(Body, EPhysicsReplicationMode::Resimulation);
			Fixture.TickPhysicsFrames(30);
			const bool bOwnerCaptures = FNetPhysFixture::HasRewindData(OwnerWorld);
			const bool bObserverCaptures = FNetPhysFixture::HasRewindData(ObserverWorld);
			const bool bServerCaptures = FNetPhysFixture::HasRewindData(Fixture.GetServerWorld());
			Check(TEXT("MOD-02a.2"), bOwnerCaptures && bObserverCaptures && !bServerCaptures,
				FString::Printf(TEXT("30 frames after the body was switched to Resimulation the owner captures rewind history: %d, the observer: %d (both expected), the server: %d (not expected)"), bOwnerCaptures ? 1 : 0, bObserverCaptures ? 1 : 0, bServerCaptures ? 1 : 0));

			const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
			const int32 NumResimsBefore = CountOwnerResims();
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			Fixture.TickPhysicsFrames(60);
			const int32 NumResimsAsResimulation = CountOwnerResims() - NumResimsBefore;
			const double ErrorAsResimulation = MeasureErrorNow(Body, FNetPhysFixture::GetClientWorldIndex(OwnerClient));
			Check(TEXT("MOD-02a.3"), NumResimsAsResimulation == 1 && ErrorAsResimulation <= ToleranceCm,
				FString::Printf(TEXT("as a Resimulation body a %.0f cm displacement on the owner was corrected by %d resimulations (one expected) to %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResimsAsResimulation, ErrorAsResimulation, ToleranceCm));

			SetModeEverywhere(Body, EPhysicsReplicationMode::PredictiveInterpolation);
			Fixture.TickPhysicsFrames(30);
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			Fixture.TickPhysicsFrames(NumFramesToConverge);
			const int32 NumResimsAfterSwitchingAway = CountOwnerResims() - NumResimsBefore - NumResimsAsResimulation;
			const double ErrorAfterSwitchingAway = MeasureErrorNow(Body, FNetPhysFixture::GetClientWorldIndex(OwnerClient));
			Check(TEXT("MOD-02a.4"), NumResimsAfterSwitchingAway == 0 && ErrorAfterSwitchingAway <= ToleranceCm,
				FString::Printf(TEXT("switched back to PredictiveInterpolation a %.0f cm displacement on the owner caused %d resimulations (none expected) and ended %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResimsAfterSwitchingAway, ErrorAfterSwitchingAway, ToleranceCm));

			/** Characterization: rewind capture, once started for a Resimulation body, stays on after the last such body is gone. */
			const bool bCaptureStays = FNetPhysFixture::HasRewindData(OwnerWorld) && FNetPhysFixture::HasRewindData(ObserverWorld);
			Check(TEXT("MOD-02a.5"), bCaptureStays, FString::Printf(TEXT("the clients still capture rewind history after the only Resimulation body was switched away: %d (pinned: they do)"), bCaptureStays ? 1 : 0));

			const int32 PingDependentBodies[] = { Body.Index };
			Fixture.GetRecorder().AddRowsToHash(RecorderHash, DisplaceFrame, PingDependentBodies);
			RecorderHash.Add(NumResimsAsResimulation);
		}, Needs);

		Case(TEXT("MOD-02b Mode switched on one machine only"), [this, Context]()
		{
			RunServerStopsStamping(Context, TEXT("MOD-02b"));

			/** The client half: the owner alone leaves Resimulation while the server keeps stamping. */
			if (!Fixture.HasHost() || Fixture.GetHost().NumBodies() == 0)
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysBodyId Body{ 0 };
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const EPhysicsReplicationMode ClientModes[] = { EPhysicsReplicationMode::PredictiveInterpolation, EPhysicsReplicationMode::Default };
			const TCHAR* CheckIds[] = { TEXT("MOD-02b.5.PredictiveInterpolation"), TEXT("MOD-02b.5.Default") };
			for (int32 ModeIndex = 0; ModeIndex < UE_ARRAY_COUNT(ClientModes); ++ModeIndex)
			{
				Host.SetBodyMode(Body, OwnerWorld, ClientModes[ModeIndex]);
				Fixture.TickPhysicsFrames(30);
				Fixture.ResetStatusSummaries();
				const int32 NumResimsBefore = CountOwnerResims();
				Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
				Fixture.TickPhysicsFrames(NumFramesToConverge);
				const int32 NumResims = CountOwnerResims() - NumResimsBefore;
				const double ErrorCm = MeasureErrorNow(Body, OwnerWorld);
				const FNetPhysBodyStatusSummary OwnerSummary = Fixture.GetStatusSummary(Body, OwnerClient);
				const FNetPhysBodyStatusSummary ObserverSummary = Fixture.GetStatusSummary(Body, ObserverClient);
				FNetPhysReceivedMovement Movement;
				const bool bHasMovement = Host.GetReceivedMovement(Body, OwnerClient, Movement);
				LogValue(*FString::Printf(TEXT("OwnerErrorCm.ClientOnly%s"), GetModeName(ClientModes[ModeIndex])), ErrorCm);
				const bool bOwnerFollowsItsOwnMode = OwnerSummary.NumPollsWithTarget > 0 && OwnerSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(ClientModes[ModeIndex]);
				const bool bObserverUnchanged = ObserverSummary.NumPollsWithTarget > 0 && ObserverSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation);
				Check(CheckIds[ModeIndex], bOwnerFollowsItsOwnMode && bObserverUnchanged && NumResims == 0 && ErrorCm <= ToleranceCm && bHasMovement && Movement.ServerFrame > 0,
					FString::Printf(TEXT("with the owner alone switched to %s: effective modes seen on the owner 0x%x over %d frames with a target (its own mode expected), on the observer 0x%x (Resimulation expected); %d resimulations for a %.0f cm displacement (none expected), %.3f cm from the server after (tolerance %.1f); the server still stamps its states (frame %d)"),
						GetModeName(ClientModes[ModeIndex]), OwnerSummary.EffectiveModesSeen, OwnerSummary.NumPollsWithTarget, ObserverSummary.EffectiveModesSeen, NumResims, DisplacementCm, ErrorCm, ToleranceCm, Movement.ServerFrame));
			}
		}, Needs);

		Case(TEXT("MOD-04a Fallback: no server frame"), [this, Context]()
		{
			RunServerStopsStamping(Context, TEXT("MOD-04a"));
		}, Needs);

		Case(TEXT("MOD-04b Fallback: target older than the rewind history"), [this, Context]()
		{
			RunTargetOlderThanHistory(Context, /*ClampedFrames*/ 4);
		}, Needs);

		Control(TEXT("MOD-04b"), { TEXT("MOD-04b.1"), TEXT("MOD-04b.2") }, [this, Context]()
		{
			RunTargetOlderThanHistory(Context, /*ClampedFrames*/ 0);
		}, Needs);

		Case(TEXT("MOD-03a Simulated proxies switched by the SimProxyRepMode console variable"), [this, Context]()
		{
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.CVars.Add({ TEXT("np2.Resim.SimProxyRepMode"), TEXT("1") });
			if (!SetUpWithFloor(Options))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			/** The console variable acts through the settings component: only the body that has one is switched. */
			FNetPhysBodyParams SettingsParams = MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, -600.0);
			SettingsParams.bHasSettings = true;
			const FNetPhysBodyId SettingsBody = Host.SpawnBody(SettingsParams);
			const FNetPhysBodyId PlainBody = Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, 600.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			Fixture.ResetStatusSummaries();
			const int32 NumResimsBefore = CountOwnerResims();
			Fixture.DisplaceOnClient(SettingsBody, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			Fixture.TickPhysicsFrames(NumFramesToConverge);
			const int32 NumResimsForSettingsBody = CountOwnerResims() - NumResimsBefore;
			Fixture.DisplaceOnClient(PlainBody, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			Fixture.TickPhysicsFrames(NumFramesToConverge);
			const int32 NumResimsForPlainBody = CountOwnerResims() - NumResimsBefore - NumResimsForSettingsBody;

			const FNetPhysBodyStatusSummary SettingsOnOwner = Fixture.GetStatusSummary(SettingsBody, OwnerClient);
			const FNetPhysBodyStatusSummary SettingsOnObserver = Fixture.GetStatusSummary(SettingsBody, ObserverClient);
			const FNetPhysBodyStatusSummary PlainOnOwner = Fixture.GetStatusSummary(PlainBody, OwnerClient);
			const uint32 InterpolationBit = FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::PredictiveInterpolation);
			Check(TEXT("MOD-03a.1"), SettingsOnOwner.Last.RequestedMode == EPhysicsReplicationMode::PredictiveInterpolation && SettingsOnOwner.EffectiveModesSeen == InterpolationBit && SettingsOnObserver.Last.RequestedMode == EPhysicsReplicationMode::PredictiveInterpolation && SettingsOnObserver.EffectiveModesSeen == InterpolationBit,
				FString::Printf(TEXT("the Resimulation body with a settings component: requested mode %d on the owner and %d on the observer (PredictiveInterpolation, 1, expected on both, neither owns it), effective modes seen 0x%x and 0x%x"),
					static_cast<int32>(SettingsOnOwner.Last.RequestedMode), static_cast<int32>(SettingsOnObserver.Last.RequestedMode), SettingsOnOwner.EffectiveModesSeen, SettingsOnObserver.EffectiveModesSeen));
			Check(TEXT("MOD-03a.2"), PlainOnOwner.Last.RequestedMode == EPhysicsReplicationMode::Resimulation && PlainOnOwner.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation),
				FString::Printf(TEXT("the Resimulation body without a settings component keeps requested mode %d (Resimulation, 2, expected) and effective modes 0x%x"), static_cast<int32>(PlainOnOwner.Last.RequestedMode), PlainOnOwner.EffectiveModesSeen));
			const double SettingsErrorCm = MeasureErrorNow(SettingsBody, OwnerWorld);
			const double PlainErrorCm = MeasureErrorNow(PlainBody, OwnerWorld);
			LogValue(TEXT("OwnerErrorCm.SettingsBody"), SettingsErrorCm);
			LogValue(TEXT("OwnerErrorCm.PlainBody"), PlainErrorCm);
			Check(TEXT("MOD-03a.3"), SettingsErrorCm <= ToleranceCm && PlainErrorCm <= ToleranceCm && NumResimsForSettingsBody == 0 && NumResimsForPlainBody == 1,
				FString::Printf(TEXT("both converge after a %.0f cm displacement on the owner: %.3f cm with %d resimulations for the switched body (none expected), %.3f cm with %d for the other (one expected); tolerance %.1f cm"), DisplacementCm, SettingsErrorCm, NumResimsForSettingsBody, PlainErrorCm, NumResimsForPlainBody, ToleranceCm));

			/** Characterization: the override is applied once when the component begins play; a later mode set on the machine replaces it and nothing puts it back. */
			Host.SetBodyMode(SettingsBody, OwnerWorld, EPhysicsReplicationMode::Resimulation);
			Fixture.TickPhysicsFrames(30);
			Fixture.ResetStatusSummaries();
			Fixture.TickPhysicsFrames(30);
			const FNetPhysBodyStatusSummary AfterSet = Fixture.GetStatusSummary(SettingsBody, OwnerClient);
			Check(TEXT("MOD-03a.4"), AfterSet.Last.RequestedMode == EPhysicsReplicationMode::Resimulation && AfterSet.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation),
				FString::Printf(TEXT("60 frames after the owner set the switched body back to Resimulation its requested mode is %d and its effective modes 0x%x (pinned: Resimulation, the override is not applied again)"), static_cast<int32>(AfterSet.Last.RequestedMode), AfterSet.EffectiveModesSeen));

			const int32 PingDependentBodies[] = { SettingsBody.Index };
			Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
		}, Needs);

		Case(TEXT("MOD-03b Owner in Resimulation and the same pawn in PredictiveInterpolation on the observer"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysBodyId Pawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), OwnerClient);
			if (!TickUntilReady(30))
			{
				return;
			}
			const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
			if (!Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames")))
			{
				return;
			}
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 ObserverWorld = FNetPhysFixture::GetClientWorldIndex(ObserverClient);
			/** The mode is set on the observer alone, the way the settings asset or the console variable would for a simulated proxy. */
			Host.SetBodyMode(Pawn, ObserverWorld, EPhysicsReplicationMode::PredictiveInterpolation);
			Fixture.TickPhysicsFrames(30);
			Fixture.ResetStatusSummaries();
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			Host.SetPawnMoveInput(Pawn, FVector2D(1.0, 0.0));
			Fixture.TickPhysicsFrames(30);
			Host.SetPawnMoveInput(Pawn, FVector2D::ZeroVector);
			Fixture.TickPhysicsFrames(150);

			FNetPhysStateRow StartRow;
			FNetPhysStateRow EndRow;
			const int32 LatestServerFrame = Fixture.GetRecorder().GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Pawn.Index);
			const bool bHasRows = Fixture.GetRecorder().FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, BaseServerFrame, ENetPhysPass::Last, StartRow) && Fixture.GetRecorder().FindState(FNetPhysFixture::ServerWorldIndex, Pawn.Index, LatestServerFrame, ENetPhysPass::Last, EndRow);
			const double TravelCm = bHasRows ? FVector::Dist(StartRow.Position, EndRow.Position) : 0.0;
			const double OwnerErrorCm = MeasureErrorNow(Pawn, OwnerWorld);
			const double ObserverErrorCm = MeasureErrorNow(Pawn, ObserverWorld);
			LogValue(TEXT("TravelCm"), TravelCm);
			LogValue(TEXT("OwnerErrorCm"), OwnerErrorCm);
			LogValue(TEXT("ObserverErrorCm"), ObserverErrorCm);
			Check(TEXT("MOD-03b.1"), TravelCm > 50.0 && OwnerErrorCm <= ToleranceCm && ObserverErrorCm <= ToleranceCm,
				FString::Printf(TEXT("after the pawn was driven %.1f cm and came to rest the owner has it %.3f cm and the observer %.3f cm from the server's; tolerance %.1f cm"), TravelCm, OwnerErrorCm, ObserverErrorCm, ToleranceCm));
			const FNetPhysBodyStatusSummary ObserverSummary = Fixture.GetStatusSummary(Pawn, ObserverClient);
			Check(TEXT("MOD-03b.2"), ObserverSummary.NumPollsWithTarget > 0 && ObserverSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::PredictiveInterpolation),
				FString::Printf(TEXT("the observer ran the pawn with effective modes 0x%x over %d frames with a target (PredictiveInterpolation alone expected)"), ObserverSummary.EffectiveModesSeen, ObserverSummary.NumPollsWithTarget));
			/** The observer's rows follow the measured ping; the owner's are its own prediction. */
			RecorderHash.Add(Fixture.GetRecorder().NumResims(ObserverWorld));
		}, Needs | ENetPhysHostCapability::Pawn);

		Case(TEXT("MOD-04d Fallback: lag above the latency setting"), [this, Context]()
		{
			/** 100 ms of supported latency are 3 frames of history, fewer than the frames the owner runs ahead of the states it receives. */
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.PhysicsSettings.PhysicsPrediction.MaxSupportedLatencyPrediction = 100.0f;
			if (!SetUpWithFloor(Options))
			{
				return;
			}
			const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, 0.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			Fixture.ResetStatusSummaries();
			const int32 NumResimsBefore = CountOwnerResims();
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			Fixture.TickPhysicsFrames(NumFramesToConverge);
			const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Body, OwnerClient);
			const uint32 OlderThanHistoryBit = 1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::TargetOlderThanRewindHistory);
			Check(TEXT("MOD-04d.1"), Summary.NumPollsWithTarget > 0 && Summary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::PredictiveInterpolation) && Summary.FallbackReasonsSeen == OlderThanHistoryBit,
				FString::Printf(TEXT("with 100 ms of supported latency and 3 frames of lag the Resimulation body ran with effective modes 0x%x (PredictiveInterpolation alone expected) for fallback reasons 0x%x (target older than the history alone expected) over %d frames with a target"), Summary.EffectiveModesSeen, Summary.FallbackReasonsSeen, Summary.NumPollsWithTarget));
			const int32 NumResims = CountOwnerResims() - NumResimsBefore;
			const double ErrorCm = MeasureErrorNow(Body, OwnerWorld);
			LogValue(TEXT("OwnerErrorCm"), ErrorCm);
			Check(TEXT("MOD-04d.2"), NumResims == 0 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("a %.0f cm displacement on the owner caused %d resimulations (none expected) and ended %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResims, ErrorCm, ToleranceCm));
			const int32 PingDependentBodies[] = { Body.Index };
			Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
		}, Needs);

		Case(TEXT("MOD-04e Fallback: target ahead of the client"), [this, Context]()
		{
			RunClientBehindServer(Context, TEXT("MOD-04e"), /*bInterpolateWhenBehind*/ true);
		}, Needs);

		Case(TEXT("MOD-04f No fallback for a target ahead of the client with ApplyPredictiveInterpolationWhenBehindServer off"), [this, Context]()
		{
			RunClientBehindServer(Context, TEXT("MOD-04f"), /*bInterpolateWhenBehind*/ false);
		}, Needs);

		Case(TEXT("MOD-04g Fallback: waiting for a server frame"), [this, Context]()
		{
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.CVars.Add({ TEXT("np2.Resim.DisableReplicationOnInteraction"), TEXT("1") });
			if (!SetUpWithFloor(Options))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			/** An interpolated body resting on a Resimulation body is in its island: its replication is suspended while they touch. */
			Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, 0.0));
			FNetPhysBodyParams RiderParams = MakeRestingBodyParams(EPhysicsReplicationMode::PredictiveInterpolation, 0.0);
			RiderParams.Location.Z += 2.0 * Host.GetBodyHalfHeight() + 0.5;
			const FNetPhysBodyId Rider = Host.SpawnBody(RiderParams);
			if (!TickUntilReady(90))
			{
				return;
			}
			Fixture.ResetStatusSummaries();
			Fixture.TickPhysicsFrames(60);
			const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Rider, OwnerClient);
			LogValue(TEXT("EffectiveModesSeen"), Summary.EffectiveModesSeen);
			LogValue(TEXT("FallbackReasonsSeen"), Summary.FallbackReasonsSeen);
			LogValue(TEXT("ResultsSeen"), Summary.ResultsSeen);
			Check(TEXT("MOD-04g.1"), Summary.NumPollsWithTarget > 0 && Summary.HasSeenFallbackReason(EPhysicsReplicationFallbackReason::WaitingForServerFrame) && Summary.HasSeenResult(EPhysicsReplicationTargetResult::SkippedDuringInteraction),
				FString::Printf(TEXT("the PredictiveInterpolation body resting on a Resimulation body: fallback reasons seen 0x%x (waiting for a server frame expected among them), results seen 0x%x (skipped during interaction expected among them), effective modes 0x%x, over %d frames with a target"), Summary.FallbackReasonsSeen, Summary.ResultsSeen, Summary.EffectiveModesSeen, Summary.NumPollsWithTarget));
			RecorderHash.Add(static_cast<int32>(Summary.FallbackReasonsSeen));
			RecorderHash.Add(static_cast<int32>(Summary.ResultsSeen));
		}, Needs);

		Case(TEXT("MOD-04h Fallback: replication LOD"), [this, Context]()
		{
			/** The LOD forced on, with no focal particle registered: every stamped target is in its outer zone. */
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.CVars.Add({ TEXT("p.ReplicationLOD.OverrideEnabled"), TEXT("1") });
			if (!SetUpWithFloor(Options))
			{
				return;
			}
			const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, 0.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			Fixture.ResetStatusSummaries();
			const int32 NumResimsBefore = CountOwnerResims();
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			Fixture.TickPhysicsFrames(NumFramesToConverge);
			const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Body, OwnerClient);
			const uint32 LodBit = 1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::ReplicationLOD);
			Check(TEXT("MOD-04h.1"), Summary.NumPollsWithTarget > 0 && Summary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::PredictiveInterpolation) && Summary.FallbackReasonsSeen == LodBit,
				FString::Printf(TEXT("with the replication LOD forced on the Resimulation body ran with effective modes 0x%x (PredictiveInterpolation alone expected) for fallback reasons 0x%x (replication LOD alone expected) over %d frames with a target"), Summary.EffectiveModesSeen, Summary.FallbackReasonsSeen, Summary.NumPollsWithTarget));
			const int32 NumResims = CountOwnerResims() - NumResimsBefore;
			const double ErrorCm = MeasureErrorNow(Body, FNetPhysFixture::GetClientWorldIndex(OwnerClient));
			LogValue(TEXT("OwnerErrorCm"), ErrorCm);
			Check(TEXT("MOD-04h.2"), NumResims == 0 && ErrorCm <= ToleranceCm, FString::Printf(TEXT("a %.0f cm displacement on the owner caused %d resimulations (none expected) and ended %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResims, ErrorCm, ToleranceCm));
			const int32 PingDependentBodies[] = { Body.Index };
			Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
		}, Needs);

		Case(TEXT("MOD-05 An interpolated body across a resim"), [this, Context]()
		{
			/** Characterization: after a resimulation a PredictiveInterpolation body is put back where it was before it, so what the resimulation did to it is undone. */
			const double PutBackCm = MeasureInterpolatedBodyAfterResim(Context, TEXT("np2.Resim.KeepResimStateForNonResimReplicatedObjects"), TEXT("0"));
			Fixture.TearDown();
			const double KeptCm = MeasureInterpolatedBodyAfterResim(Context, TEXT("np2.Resim.KeepResimStateForNonResimReplicatedObjects"), TEXT("1"));
			if (PutBackCm < 0.0 || KeptCm < 0.0)
			{
				return;
			}
			LogValue(TEXT("OffServerPathCm.PutBack"), PutBackCm);
			LogValue(TEXT("OffServerPathCm.Kept"), KeptCm);
			Check(TEXT("MOD-05.1"), PutBackCm >= MinPutBackCm, FString::Printf(TEXT("on the first step after a resimulation that replayed it on the server's states, the interpolated body the owner had moved 30 cm is %.3f cm off the server's path (pinned: put back where one step of interpolation had left it, at least %.1f cm)"), PutBackCm, MinPutBackCm));
			Check(TEXT("MOD-05.2"), KeptCm <= 5.0, FString::Printf(TEXT("with np2.Resim.KeepResimStateForNonResimReplicatedObjects 1 the same body is %.3f cm off the server's path on that step (at most 5 cm expected: it keeps the resimulated state)"), KeptCm));
		}, Needs);

		Case(TEXT("MOD-09a Default mode hard snap distance.ByBehaviour"), [this, Context]()
		{
			int32 LargeFrames = 0;
			int32 SmallFrames = 0;
			/** 500 cm is beyond the project's hard snap distance of 400 cm, 50 cm is not. */
			if (!MeasureFramesToConverge(Context, EPhysicsReplicationMode::Default, nullptr, nullptr, 500.0, 50.0, LargeFrames, SmallFrames))
			{
				return;
			}
			LogValue(TEXT("FramesToConverge.500cm"), LargeFrames);
			LogValue(TEXT("FramesToConverge.50cm"), SmallFrames);
			Check(TEXT("MOD-09a.1"), LargeFrames <= MaxSnapFrames && SmallFrames >= LargeFrames + 3,
				FString::Printf(TEXT("a Default body moved 500 cm on the owner is back within %.1f cm of the server after %d frames (a snap expected: at most %d) and one moved 50 cm after %d frames (a gradual correction expected: at least 3 frames more)"), ToleranceCm, LargeFrames, MaxSnapFrames, SmallFrames));
		}, Needs);

		Case(TEXT("MOD-09b Default mode with AlwaysHardSnap.ByBehaviour"), [this, Context]()
		{
			int32 LargeFrames = 0;
			int32 SmallFrames = 0;
			if (!MeasureFramesToConverge(Context, EPhysicsReplicationMode::Default, TEXT("p.AlwaysHardSnap"), TEXT("1"), 500.0, 50.0, LargeFrames, SmallFrames))
			{
				return;
			}
			LogValue(TEXT("FramesToConverge.500cm"), LargeFrames);
			LogValue(TEXT("FramesToConverge.50cm"), SmallFrames);
			Check(TEXT("MOD-09b.1"), LargeFrames <= MaxSnapFrames && SmallFrames <= MaxSnapFrames,
				FString::Printf(TEXT("with p.AlwaysHardSnap 1 a Default body moved 500 cm on the owner is back within %.1f cm of the server after %d frames and one moved 50 cm after %d frames (a snap expected for both: at most %d)"), ToleranceCm, LargeFrames, SmallFrames, MaxSnapFrames));
		}, Needs);

		Case(TEXT("MOD-10a PredictiveInterpolation hard snap.ByBehaviour"), [this, Context]()
		{
			int32 PlainLargeFrames = 0;
			int32 PlainSmallFrames = 0;
			int32 SnapLargeFrames = 0;
			int32 SnapSmallFrames = 0;
			if (!MeasureFramesToConverge(Context, EPhysicsReplicationMode::PredictiveInterpolation, TEXT("np2.PredictiveInterpolation.AlwaysHardSnap"), TEXT("0"), 200.0, 50.0, PlainLargeFrames, PlainSmallFrames))
			{
				return;
			}
			Fixture.TearDown();
			if (!MeasureFramesToConverge(Context, EPhysicsReplicationMode::PredictiveInterpolation, TEXT("np2.PredictiveInterpolation.AlwaysHardSnap"), TEXT("1"), 200.0, 50.0, SnapLargeFrames, SnapSmallFrames))
			{
				return;
			}
			LogValue(TEXT("FramesToConverge.Plain.200cm"), PlainLargeFrames);
			LogValue(TEXT("FramesToConverge.Plain.50cm"), PlainSmallFrames);
			LogValue(TEXT("FramesToConverge.AlwaysHardSnap.200cm"), SnapLargeFrames);
			LogValue(TEXT("FramesToConverge.AlwaysHardSnap.50cm"), SnapSmallFrames);
			Check(TEXT("MOD-10a.1"), SnapLargeFrames <= MaxSnapFrames && SnapSmallFrames <= MaxSnapFrames,
				FString::Printf(TEXT("with np2.PredictiveInterpolation.AlwaysHardSnap 1 an interpolated body moved 200 cm on the owner is back within %.1f cm of the server after %d frames and one moved 50 cm after %d frames (a snap expected for both: at most %d)"), ToleranceCm, SnapLargeFrames, SnapSmallFrames, MaxSnapFrames));
			Check(TEXT("MOD-10a.2"), PlainLargeFrames >= SnapLargeFrames + 3 && PlainSmallFrames >= SnapSmallFrames + 3 && PlainLargeFrames < NumFramesToConverge && PlainSmallFrames < NumFramesToConverge,
				FString::Printf(TEXT("without it the same bodies take %d and %d frames (a gradual correction expected: at least 3 frames more than the snap, and under %d)"), PlainLargeFrames, PlainSmallFrames, NumFramesToConverge));
		}, Needs);

		Case(TEXT("MOD-10b PredictiveInterpolation follows a moving target"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::PredictiveInterpolation, 0.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			/** Pushed on the server alone, the body moves on the clients only because replication moves it. */
			const int32 ScriptStartFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) + 10;
			FNetPhysScriptedForce Push;
			Push.BodyIndex = Body.Index;
			Push.Acceleration = FVector(1000.0, 0.0, 0.0);
			Push.StartServerFrame = ScriptStartFrame;
			Push.EndServerFrame = ScriptStartFrame + 60;
			Push.OnlyWorldIndex = FNetPhysFixture::ServerWorldIndex;
			Recorder.AddScriptedForce(Push);
			const int32 NumResimsBefore = CountOwnerResims();
			Fixture.TickPhysicsFrames(240);

			const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
			FNetPhysStateRow StartRow;
			FNetPhysStateRow EndRow;
			const bool bHasRows = Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, ScriptStartFrame, ENetPhysPass::Last, StartRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame, ENetPhysPass::Last, EndRow);
			const double TravelCm = bHasRows ? FVector::Dist(StartRow.Position, EndRow.Position) : 0.0;
			int32 NumFramesCompared = 0;
			const double MaxErrorWhileMovingCm = Recorder.MeasureMaxPositionError(OwnerWorld, FNetPhysFixture::ServerWorldIndex, Body.Index, ScriptStartFrame, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
			const double ErrorAtRestCm = MeasureErrorNow(Body, OwnerWorld);
			const int32 NumResims = CountOwnerResims() - NumResimsBefore;
			LogValue(TEXT("TravelCm"), TravelCm);
			LogValue(TEXT("MaxErrorWhileMovingCm"), MaxErrorWhileMovingCm);
			LogValue(TEXT("ErrorAtRestCm"), ErrorAtRestCm);
			Check(TEXT("MOD-10b.1"), TravelCm > 100.0 && NumFramesCompared > 200 && MaxErrorWhileMovingCm <= MaxInterpolationLagCm && MaxErrorWhileMovingCm < TravelCm / 2.0,
				FString::Printf(TEXT("while the server's body slid %.1f cm the owner's interpolated copy was at most %.3f cm from it at the same server frame over %d frames; ceiling %.0f cm, and under half the travel"), TravelCm, MaxErrorWhileMovingCm, NumFramesCompared, MaxInterpolationLagCm));
			Check(TEXT("MOD-10b.2"), ErrorAtRestCm <= ToleranceCm && NumResims == 0, FString::Printf(TEXT("once the body rests the owner's copy is %.3f cm from the server's (tolerance %.1f cm), with %d resimulations (none expected)"), ErrorAtRestCm, ToleranceCm, NumResims));
			RecorderHash.Add(NumResims);
		}, Needs);

		Case(TEXT("MOD-12 A custom replication through the factory"), [this, Context]()
		{
			const TSharedRef<UE::NetPhysics::Tests::Private::FNetPhysReplicationCounts> Counts = MakeShared<UE::NetPhysics::Tests::Private::FNetPhysReplicationCounts>();
			/** The factory is process-wide: installed for this fixture alone and taken out again before the case ends. */
			const TSharedPtr<IPhysicsReplicationFactory> PreviousFactory = FPhysScene_Chaos::PhysicsReplicationFactory;
			FPhysScene_Chaos::PhysicsReplicationFactory = MakeShared<UE::NetPhysics::Tests::Private::FNetPhysCountingReplicationFactory>(Counts);
			RunWithCustomReplication(Context, Counts);
			Fixture.TearDown();
			FPhysScene_Chaos::PhysicsReplicationFactory = PreviousFactory;
		}, Needs);

		Case(TEXT("MOD-06 Resimulation body without a network physics component"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			/** A body that drifts at a steady speed above the floor: the server's states of it change every frame. */
			FNetPhysBodyParams BodyParams;
			BodyParams.Location = FVector(-1000.0, 0.0, 300.0);
			BodyParams.bEnableGravity = false;
			BodyParams.LinearDamping = 0.0f;
			BodyParams.LinearVelocity = FVector(100.0, 0.0, 0.0);
			const FNetPhysBodyId Body = Host.SpawnBody(BodyParams);
			if (!TickUntilReady(30))
			{
				return;
			}
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 Worlds[] = { FNetPhysFixture::GetClientWorldIndex(OwnerClient), FNetPhysFixture::GetClientWorldIndex(ObserverClient) };
			const int32 Clients[] = { OwnerClient, ObserverClient };
			const TCHAR* ClientNames[] = { TEXT("owner"), TEXT("observer") };
			const TCHAR* CheckIds[] = { TEXT("MOD-06.1.Owner"), TEXT("MOD-06.1.Observer") };
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			for (int32 Index = 0; Index < UE_ARRAY_COUNT(Worlds); ++Index)
			{
				const int32 NumResimsBefore[] = { Recorder.NumResims(Worlds[0]), Recorder.NumResims(Worlds[1]) };
				Fixture.DisplaceOnClient(Body, Clients[Index], FVector(0.0, DisplacementCm, 0.0));
				Fixture.TickPhysicsFrames(60);
				const int32 NumResimsHere = Recorder.NumResims(Worlds[Index]) - NumResimsBefore[Index];
				const int32 NumResimsThere = Recorder.NumResims(Worlds[1 - Index]) - NumResimsBefore[1 - Index];
				const double ErrorCm = MeasureErrorNow(Body, Worlds[Index]);
				LogValue(*FString::Printf(TEXT("ErrorCm.%s"), ClientNames[Index]), ErrorCm);
				Check(CheckIds[Index], NumResimsHere == 1 && NumResimsThere == 0 && ErrorCm <= ToleranceCm,
					FString::Printf(TEXT("a %.0f cm displacement of the drifting body on the %s was corrected by %d resimulations there (one expected) and %d on the other client (none expected), to %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, ClientNames[Index], NumResimsHere, NumResimsThere, ErrorCm, ToleranceCm));
			}
			Recorder.AddRowsToHash(RecorderHash, BaseServerFrame);
		}, Needs);

		Case(TEXT("MOD-07b Mode None as a forced follower in a resim"), [this, Context]()
		{
			if (!SetUpWithFloor(MakeFixtureOptions(Context)))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysBodyId ResimBody = Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, 0.0));
			/** A None body that drifts at a steady speed: where it was on a past frame is not where it is now. */
			FNetPhysBodyParams FollowerParams;
			FollowerParams.Mode = EPhysicsReplicationMode::None;
			FollowerParams.Location = FVector(-1000.0, 600.0, 300.0);
			FollowerParams.bEnableGravity = false;
			FollowerParams.LinearDamping = 0.0f;
			FollowerParams.LinearVelocity = FVector(100.0, 0.0, 0.0);
			const FNetPhysBodyId Follower = Host.SpawnBody(FollowerParams);
			if (!TickUntilReady(30))
			{
				return;
			}
			const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);

			/** Moved on the owner alone, the None body is off the server's path: a body resimulated onto server states would show it. */
			Fixture.DisplaceOnClient(Follower, OwnerClient, FVector(0.0, DisplacementCm, 0.0));
			Fixture.TickPhysicsFrames(30);
			const double ErrorBefore = MeasureErrorNow(Follower, OwnerWorld);
			const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);
			Fixture.RequestResim(ResimBody, OwnerClient, 8);
			Fixture.TickPhysicsFrames(30);
			const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
			if (!Check(TEXT("MOD-07b.Resim"), NumResims == 1, FString::Printf(TEXT("the owner ran %d resimulations when asked for one on behalf of the Resimulation body"), NumResims)))
			{
				return;
			}
			const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
			double MaxPathDifferenceCm = 0.0;
			double PathLengthCm = 0.0;
			int32 NumFramesCompared = 0;
			FNetPhysStateRow FirstForwardRow;
			for (int32 StepIndex = 0; StepIndex < Resim.NumSteps; ++StepIndex)
			{
				FNetPhysStateRow ForwardRow;
				FNetPhysStateRow ResimRow;
				if (Recorder.FindState(OwnerWorld, Follower.Index, Resim.StartServerFrame + StepIndex, ENetPhysPass::First, ForwardRow) && Recorder.FindState(OwnerWorld, Follower.Index, Resim.StartServerFrame + StepIndex, ENetPhysPass::Last, ResimRow) && ResimRow.Pass > 0)
				{
					FirstForwardRow = NumFramesCompared == 0 ? ForwardRow : FirstForwardRow;
					++NumFramesCompared;
					MaxPathDifferenceCm = FMath::Max(MaxPathDifferenceCm, FVector::Dist(ForwardRow.Position, ResimRow.Position));
					PathLengthCm = FVector::Dist(ForwardRow.Position, FirstForwardRow.Position);
				}
			}
			LogValue(TEXT("ResimSteps"), Resim.NumSteps);
			LogValue(TEXT("FollowerPathDifferenceCm"), MaxPathDifferenceCm);
			LogValue(TEXT("FollowerPathLengthCm"), PathLengthCm);
			Check(TEXT("MOD-07b.1"), NumFramesCompared == Resim.NumSteps && Resim.NumSteps >= 2 && MaxPathDifferenceCm <= 0.001 && PathLengthCm > 10.0,
				FString::Printf(TEXT("on the %d resimulated steps (%d compared) the None body was at most %.5f cm from where it was the first time it simulated the same frames, along a path of %.2f cm (the recorded path expected, to 0.001 cm)"), Resim.NumSteps, NumFramesCompared, MaxPathDifferenceCm, PathLengthCm));

			const double ErrorAfter = MeasureErrorNow(Follower, OwnerWorld);
			LogValue(TEXT("FollowerErrorBeforeCm"), ErrorBefore);
			LogValue(TEXT("FollowerErrorAfterCm"), ErrorAfter);
			/** A None body is never corrected, so a drifting one also trails the server's by the frames the owner runs ahead: the distance before is the 50 cm and that. */
			Check(TEXT("MOD-07b.2"), ErrorBefore >= DisplacementCm - ToleranceCm && FMath::Abs(ErrorAfter - ErrorBefore) <= 0.5,
				FString::Printf(TEXT("the None body was %.3f cm from the server's before the resimulation and %.3f cm after (at least the %.0f cm it was moved expected, and the same after to 0.5 cm): the resimulation did not put it on the server's states"), ErrorBefore, ErrorAfter, DisplacementCm));

			Recorder.AddRowsToHash(RecorderHash, Resim.StartServerFrame);
		}, Needs);

		Case(TEXT("MOD-08 Default mode on the physics thread flow"), [this, Context]()
		{
			FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
			Options.CVars.Add({ TEXT("np2.EnableDefaultReplication"), TEXT("1") });
			if (!SetUpWithFloor(Options))
			{
				return;
			}
			IHost& Host = Fixture.GetHost();
			const FNetPhysBodyId Body = Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Default, 0.0));
			if (!TickUntilReady(30))
			{
				return;
			}
			const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
			const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
			Fixture.ResetStatusSummaries();
			const int32 NumResimsBefore = CountOwnerResims();
			Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
			Fixture.TickPhysicsFrames(NumFramesToConverge);

			/** Characterization: a Default server actor stamps no frame, and an unstamped target runs as PredictiveInterpolation whatever its mode. */
			const FNetPhysBodyStatusSummary Summary = Fixture.GetStatusSummary(Body, OwnerClient);
			const bool bRunsAsInterpolation = Summary.NumPollsWithTarget > 0 && Summary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::PredictiveInterpolation)
				&& Summary.FallbackReasonsSeen == (1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::NoServerFrame)) && Summary.Last.RequestedMode == EPhysicsReplicationMode::Default;
			Check(TEXT("MOD-08.1"), bRunsAsInterpolation, FString::Printf(TEXT("the Default body on the physics thread flow: requested mode %d (Default expected), effective modes seen 0x%x (PredictiveInterpolation alone pinned), fallback reasons seen 0x%x (no server frame alone pinned), over %d frames with a target"),
				static_cast<int32>(Summary.Last.RequestedMode), Summary.EffectiveModesSeen, Summary.FallbackReasonsSeen, Summary.NumPollsWithTarget));

			const double ErrorCm = MeasureErrorNow(Body, OwnerWorld);
			const int32 NumResims = CountOwnerResims() - NumResimsBefore;
			LogValue(TEXT("OwnerErrorCm"), ErrorCm);
			Check(TEXT("MOD-08.2"), ErrorCm <= ToleranceCm && NumResims == 0, FString::Printf(TEXT("the body is %.3f cm from the server's on the owner %d frames after it was moved %.0f cm (tolerance %.1f cm), with %d resimulations (none expected)"), ErrorCm, NumFramesToConverge, DisplacementCm, ToleranceCm, NumResims));

			const int32 PingDependentBodies[] = { Body.Index };
			Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
		}, Needs);
	});
}

bool FNetPhysFlowModesMoreSpec::SetUpWithFloor(const UE::NetPhysics::Tests::FNetPhysFixtureOptions& Options)
{
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	Fixture.GetHost().SpawnFloor(0.0f);
	return true;
}

bool FNetPhysFlowModesMoreSpec::TickUntilReady(int32 NumFrames)
{
	return Fixture.TickUntilSynced() && Fixture.TickUntilBodiesReplicated() && Fixture.TickPhysicsFrames(NumFrames);
}

void FNetPhysFlowModesMoreSpec::SetModeEverywhere(UE::NetPhysics::Tests::FNetPhysBodyId Body, EPhysicsReplicationMode Mode)
{
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		Fixture.GetHost().SetBodyMode(Body, WorldIndex, Mode);
	}
}

UE::NetPhysics::Tests::FNetPhysBodyParams FNetPhysFlowModesMoreSpec::MakeRestingBodyParams(EPhysicsReplicationMode Mode, double Y)
{
	UE::NetPhysics::Tests::FNetPhysBodyParams BodyParams;
	BodyParams.Mode = Mode;
	BodyParams.Location = FVector(0.0, Y, Fixture.GetHost().GetBodyHalfHeight() + 1.0);
	return BodyParams;
}

double FNetPhysFlowModesMoreSpec::MeasureErrorNow(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 WorldIndex) const
{
	using namespace UE::NetPhysics::Tests;

	/** The server trails the clients, so the newest frames both have are the server's newest. */
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 LatestServerFrame = Recorder.GetLatestServerFrame(FNetPhysFixture::ServerWorldIndex, Body.Index);
	int32 NumFramesCompared = 0;
	const double ErrorCm = Recorder.MeasureMaxPositionError(WorldIndex, FNetPhysFixture::ServerWorldIndex, Body.Index, LatestServerFrame - 4, LatestServerFrame, ENetPhysPass::Last, NumFramesCompared);
	return NumFramesCompared > 0 ? ErrorCm : TNumericLimits<double>::Max();
}

int32 FNetPhysFlowModesMoreSpec::CountOwnerResims() const
{
	return Fixture.GetRecorder().NumResims(UE::NetPhysics::Tests::FNetPhysFixture::GetClientWorldIndex(OwnerClient));
}

const TCHAR* FNetPhysFlowModesMoreSpec::GetModeName(EPhysicsReplicationMode Mode)
{
	switch (Mode)
	{
	case EPhysicsReplicationMode::Default: return TEXT("Default");
	case EPhysicsReplicationMode::PredictiveInterpolation: return TEXT("PredictiveInterpolation");
	case EPhysicsReplicationMode::Resimulation: return TEXT("Resimulation");
	default: return TEXT("None");
	}
}

void FNetPhysFlowModesMoreSpec::RunServerStopsStamping(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWithFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, 0.0));
	if (!TickUntilReady(30))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const uint32 NoFallbackBit = 1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::None);
	const uint32 NoServerFrameBit = 1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::NoServerFrame);

	Fixture.ResetStatusSummaries();
	Fixture.TickPhysicsFrames(15);
	FNetPhysReceivedMovement StampedMovement;
	const bool bHasStampedMovement = Host.GetReceivedMovement(Body, OwnerClient, StampedMovement);
	const FNetPhysBodyStatusSummary StampedSummary = Fixture.GetStatusSummary(Body, OwnerClient);
	Check(*FString::Printf(TEXT("%s.1"), IdPrefix), bHasStampedMovement && StampedMovement.ServerFrame > 0 && StampedSummary.NumPollsWithTarget > 0 && StampedSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation) && StampedSummary.FallbackReasonsSeen == NoFallbackBit,
		FString::Printf(TEXT("with the body in Resimulation on every machine the owner's last received state carries server frame %d (above 0 expected), effective modes seen 0x%x (Resimulation alone expected) and fallback reasons seen 0x%x (none expected)"), StampedMovement.ServerFrame, StampedSummary.EffectiveModesSeen, StampedSummary.FallbackReasonsSeen));

	/** The server alone goes to Default: it stops stamping its states with a frame. */
	Host.SetBodyMode(Body, FNetPhysFixture::ServerWorldIndex, EPhysicsReplicationMode::Default);
	Fixture.TickPhysicsFrames(30);
	Fixture.ResetStatusSummaries();
	const int32 NumResimsBefore = CountOwnerResims();
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(NumFramesToConverge);
	FNetPhysReceivedMovement UnstampedMovement;
	const bool bHasUnstampedMovement = Host.GetReceivedMovement(Body, OwnerClient, UnstampedMovement);
	const FNetPhysBodyStatusSummary UnstampedSummary = Fixture.GetStatusSummary(Body, OwnerClient);
	Check(*FString::Printf(TEXT("%s.2"), IdPrefix), bHasUnstampedMovement && UnstampedMovement.ServerFrame == 0, FString::Printf(TEXT("with the server's copy in Default the owner's last received state carries server frame %d (0 expected: a Default actor stamps none)"), UnstampedMovement.ServerFrame));
	Check(*FString::Printf(TEXT("%s.3"), IdPrefix), UnstampedSummary.NumPollsWithTarget > 0 && UnstampedSummary.Last.RequestedMode == EPhysicsReplicationMode::Resimulation && UnstampedSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::PredictiveInterpolation) && UnstampedSummary.FallbackReasonsSeen == NoServerFrameBit,
		FString::Printf(TEXT("the owner, still asking for Resimulation (requested mode %d), ran the body with effective modes 0x%x (PredictiveInterpolation alone expected) for fallback reasons 0x%x (no server frame alone expected) over %d frames with a target"),
			static_cast<int32>(UnstampedSummary.Last.RequestedMode), UnstampedSummary.EffectiveModesSeen, UnstampedSummary.FallbackReasonsSeen, UnstampedSummary.NumPollsWithTarget));
	const int32 NumResimsUnstamped = CountOwnerResims() - NumResimsBefore;
	const double ErrorUnstamped = MeasureErrorNow(Body, OwnerWorld);
	LogValue(TEXT("OwnerErrorCm.Unstamped"), ErrorUnstamped);
	Check(*FString::Printf(TEXT("%s.4"), IdPrefix), NumResimsUnstamped == 0 && ErrorUnstamped <= ToleranceCm,
		FString::Printf(TEXT("meanwhile a %.0f cm displacement on the owner caused %d resimulations (none expected) and ended %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResimsUnstamped, ErrorUnstamped, ToleranceCm));

	/** The server stamps again: the owner is back in Resimulation. */
	Host.SetBodyMode(Body, FNetPhysFixture::ServerWorldIndex, EPhysicsReplicationMode::Resimulation);
	Fixture.TickPhysicsFrames(30);
	Fixture.ResetStatusSummaries();
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const FNetPhysBodyStatusSummary ReturnedSummary = Fixture.GetStatusSummary(Body, OwnerClient);
	const int32 NumResimsReturned = CountOwnerResims() - NumResimsBefore - NumResimsUnstamped;
	const double ErrorReturned = MeasureErrorNow(Body, OwnerWorld);
	Check(*FString::Printf(TEXT("%s.5"), IdPrefix), ReturnedSummary.NumPollsWithTarget > 0 && ReturnedSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation) && ReturnedSummary.FallbackReasonsSeen == NoFallbackBit && NumResimsReturned == 1 && ErrorReturned <= ToleranceCm,
		FString::Printf(TEXT("with the server's copy back in Resimulation: effective modes seen 0x%x (Resimulation alone expected), fallback reasons 0x%x (none expected), %d resimulations for a %.0f cm displacement (one expected), %.3f cm from the server after; tolerance %.1f cm"),
			ReturnedSummary.EffectiveModesSeen, ReturnedSummary.FallbackReasonsSeen, NumResimsReturned, DisplacementCm, ErrorReturned, ToleranceCm));

	const int32 PingDependentBodies[] = { Body.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
}

void FNetPhysFlowModesMoreSpec::RunTargetOlderThanHistory(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, int32 ClampedFrames)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWithFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId Body = Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, 0.0));
	if (!TickUntilReady(30))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	const uint32 NoFallbackBit = 1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::None);
	const uint32 OlderThanHistoryBit = 1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::TargetOlderThanRewindHistory);

	/** The owner runs ahead of the states it receives by more frames than the override leaves of its history. */
	Fixture.GetSettings().SetInt(TEXT("p.Resim.ClampedFramesOverride"), ClampedFrames);
	Fixture.TickPhysicsFrames(10);
	Fixture.ResetStatusSummaries();
	const int32 NumResimsBefore = CountOwnerResims();
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(NumFramesToConverge);
	const FNetPhysBodyStatusSummary ClampedSummary = Fixture.GetStatusSummary(Body, OwnerClient);
	Check(TEXT("MOD-04b.1"), ClampedSummary.NumPollsWithTarget > 0 && ClampedSummary.Last.RequestedMode == EPhysicsReplicationMode::Resimulation && ClampedSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::PredictiveInterpolation) && ClampedSummary.FallbackReasonsSeen == OlderThanHistoryBit,
		FString::Printf(TEXT("with %d frames of rewind history the Resimulation body ran with effective modes 0x%x (PredictiveInterpolation alone expected) for fallback reasons 0x%x (target older than the history alone expected) over %d frames with a target"), ClampedFrames, ClampedSummary.EffectiveModesSeen, ClampedSummary.FallbackReasonsSeen, ClampedSummary.NumPollsWithTarget));
	const int32 NumResimsClamped = CountOwnerResims() - NumResimsBefore;
	const double ErrorClamped = MeasureErrorNow(Body, OwnerWorld);
	LogValue(TEXT("OwnerErrorCm.Clamped"), ErrorClamped);
	LogValue(TEXT("Resims.Clamped"), NumResimsClamped);
	Check(TEXT("MOD-04b.2"), NumResimsClamped == 0 && ErrorClamped <= ToleranceCm,
		FString::Printf(TEXT("meanwhile a %.0f cm displacement on the owner caused %d resimulations (none expected) and ended %.3f cm from the server; tolerance %.1f cm"), DisplacementCm, NumResimsClamped, ErrorClamped, ToleranceCm));

	/** The whole history again: the reason ends and the body is back in Resimulation. */
	Fixture.GetSettings().SetInt(TEXT("p.Resim.ClampedFramesOverride"), 0);
	Fixture.TickPhysicsFrames(30);
	Fixture.ResetStatusSummaries();
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const FNetPhysBodyStatusSummary ReturnedSummary = Fixture.GetStatusSummary(Body, OwnerClient);
	const int32 NumResimsReturned = CountOwnerResims() - NumResimsBefore - NumResimsClamped;
	const double ErrorReturned = MeasureErrorNow(Body, OwnerWorld);
	Check(TEXT("MOD-04b.3"), ReturnedSummary.NumPollsWithTarget > 0 && ReturnedSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation) && ReturnedSummary.FallbackReasonsSeen == NoFallbackBit && NumResimsReturned == 1 && ErrorReturned <= ToleranceCm,
		FString::Printf(TEXT("with the whole history back: effective modes seen 0x%x (Resimulation alone expected), fallback reasons 0x%x (none expected), %d resimulations for a %.0f cm displacement (one expected), %.3f cm from the server after; tolerance %.1f cm"),
			ReturnedSummary.EffectiveModesSeen, ReturnedSummary.FallbackReasonsSeen, NumResimsReturned, DisplacementCm, ErrorReturned, ToleranceCm));

	const int32 PingDependentBodies[] = { Body.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
}

void FNetPhysFlowModesMoreSpec::RunClientBehindServer(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* IdPrefix, bool bInterpolateWhenBehind)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ TEXT("np2.Resim.ApplyPredictiveInterpolationWhenBehindServer"), bInterpolateWhenBehind ? TEXT("1") : TEXT("0") });
	if (!SetUpWithFloor(Options))
	{
		return;
	}
	const FNetPhysBodyId Body = Fixture.GetHost().SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, 0.0));
	if (!TickUntilReady(60))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const uint32 NoFallbackBit = 1u << static_cast<uint32>(EPhysicsReplicationFallbackReason::None);

	/** The owner does not tick for 40 frames: when it goes on, the states it receives are of frames it has not simulated yet. */
	Fixture.SetTickCadence(OwnerWorld, 0, 1);
	Fixture.TickFrames(40);
	Fixture.SetTickCadence(OwnerWorld, 1, 1);
	Fixture.ResetStatusSummaries();
	Fixture.TickFrames(30);
	const FNetPhysBodyStatusSummary BehindSummary = Fixture.GetStatusSummary(Body, OwnerClient);
	LogValue(TEXT("EffectiveModesSeen.Behind"), BehindSummary.EffectiveModesSeen);
	LogValue(TEXT("FallbackReasonsSeen.Behind"), BehindSummary.FallbackReasonsSeen);
	const bool bSawAhead = BehindSummary.HasSeenFallbackReason(EPhysicsReplicationFallbackReason::TargetAheadOfClient);
	if (bInterpolateWhenBehind)
	{
		Check(*FString::Printf(TEXT("%s.1"), IdPrefix), BehindSummary.NumPollsWithTarget > 0 && bSawAhead && (BehindSummary.EffectiveModesSeen & FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::PredictiveInterpolation)) != 0,
			FString::Printf(TEXT("in the 30 frames after the owner stood still for 40: fallback reasons seen 0x%x (target ahead of the client expected among them), effective modes 0x%x (PredictiveInterpolation expected among them), over %d frames with a target"), BehindSummary.FallbackReasonsSeen, BehindSummary.EffectiveModesSeen, BehindSummary.NumPollsWithTarget));
	}
	else
	{
		Check(*FString::Printf(TEXT("%s.1"), IdPrefix), BehindSummary.NumPollsWithTarget > 0 && !bSawAhead && BehindSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation),
			FString::Printf(TEXT("in the 30 frames after the owner stood still for 40, with the fallback off: fallback reasons seen 0x%x (target ahead of the client not expected), effective modes 0x%x (Resimulation alone expected), over %d frames with a target"), BehindSummary.FallbackReasonsSeen, BehindSummary.EffectiveModesSeen, BehindSummary.NumPollsWithTarget));
	}

	/** The reason ends once the owner has caught up. */
	Fixture.TickFrames(600);
	Fixture.ResetStatusSummaries();
	const int32 NumResimsBefore = CountOwnerResims();
	Fixture.DisplaceOnClient(Body, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const FNetPhysBodyStatusSummary ReturnedSummary = Fixture.GetStatusSummary(Body, OwnerClient);
	const int32 NumResims = CountOwnerResims() - NumResimsBefore;
	const double ErrorCm = MeasureErrorNow(Body, OwnerWorld);
	Check(*FString::Printf(TEXT("%s.2"), IdPrefix), ReturnedSummary.NumPollsWithTarget > 0 && ReturnedSummary.EffectiveModesSeen == FNetPhysBodyStatusSummary::GetModeBit(EPhysicsReplicationMode::Resimulation) && ReturnedSummary.FallbackReasonsSeen == NoFallbackBit && NumResims == 1 && ErrorCm <= ToleranceCm,
		FString::Printf(TEXT("20 s later: effective modes seen 0x%x (Resimulation alone expected), fallback reasons 0x%x (none expected), %d resimulations for a %.0f cm displacement (one expected), %.3f cm from the server after; tolerance %.1f cm"),
			ReturnedSummary.EffectiveModesSeen, ReturnedSummary.FallbackReasonsSeen, NumResims, DisplacementCm, ErrorCm, ToleranceCm));
	RecorderHash.Add(static_cast<int32>(BehindSummary.FallbackReasonsSeen));
}

double FNetPhysFlowModesMoreSpec::MeasureInterpolatedBodyAfterResim(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* CVarName, const TCHAR* CVarValue)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	Options.CVars.Add({ CVarName, CVarValue });
	if (!SetUpWithFloor(Options))
	{
		return -1.0;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId ResimBody = Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, -600.0));
	const FNetPhysBodyId InterpolatedBody = Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::PredictiveInterpolation, 600.0));
	if (!TickUntilReady(60))
	{
		return -1.0;
	}
	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 NumResimsBefore = Recorder.NumResims(OwnerWorld);

	/** In the same step the owner moves the interpolated body off the server's path and is asked to resimulate from frames it has server states for. */
	Fixture.DisplaceOnClient(InterpolatedBody, OwnerClient, FVector(30.0, 0.0, 0.0));
	Fixture.RequestResim(ResimBody, OwnerClient, 14);
	Fixture.TickPhysicsFrames(6);
	const int32 NumResims = Recorder.NumResims(OwnerWorld) - NumResimsBefore;
	const FNetPhysResimRow Resim = Recorder.GetResim(OwnerWorld, NumResimsBefore);
	const int32 HeadServerFrame = Resim.StartServerFrame + Resim.NumSteps;
	FNetPhysStateRow HeadRow;
	FNetPhysStateRow ServerRow;
	const bool bHasRows = Recorder.FindState(OwnerWorld, InterpolatedBody.Index, HeadServerFrame, ENetPhysPass::Last, HeadRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, InterpolatedBody.Index, Resim.StartServerFrame, ENetPhysPass::Last, ServerRow);
	if (!Check(TEXT("MOD-05.Resim"), NumResims == 1 && Resim.NumSteps >= 12 && bHasRows, FString::Printf(TEXT("with %s %s the owner ran %d resimulations when asked for one (one expected), the first of %d steps (at least 12 expected)"), CVarName, CVarValue, NumResims, Resim.NumSteps)))
	{
		return -1.0;
	}
	Recorder.AddRowsToHash(RecorderHash, Resim.StartServerFrame, MakeArrayView(&InterpolatedBody.Index, 1));
	/** The body rests on the server, so its distance from where the server has it is its distance from the server's path. */
	return FVector::Dist(HeadRow.Position, ServerRow.Position);
}

int32 FNetPhysFlowModesMoreSpec::CountFramesToConverge(UE::NetPhysics::Tests::FNetPhysBodyId Body, int32 FromServerFrame, int32 MaxFrames) const
{
	using namespace UE::NetPhysics::Tests;

	const FNetPhysRecorder& Recorder = Fixture.GetRecorder();
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	for (int32 FrameIndex = 0; FrameIndex < MaxFrames; ++FrameIndex)
	{
		FNetPhysStateRow OwnerRow;
		FNetPhysStateRow ServerRow;
		if (Recorder.FindState(OwnerWorld, Body.Index, FromServerFrame + FrameIndex, ENetPhysPass::Last, OwnerRow) && Recorder.FindState(FNetPhysFixture::ServerWorldIndex, Body.Index, FromServerFrame + FrameIndex, ENetPhysPass::Last, ServerRow)
			&& FVector::Dist(OwnerRow.Position, ServerRow.Position) <= ToleranceCm)
		{
			return FrameIndex;
		}
	}
	return MaxFrames;
}

bool FNetPhysFlowModesMoreSpec::MeasureFramesToConverge(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, EPhysicsReplicationMode Mode, const TCHAR* CVarName, const TCHAR* CVarValue, double LargeCm, double SmallCm, int32& OutLargeFrames, int32& OutSmallFrames)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (CVarName != nullptr)
	{
		Options.CVars.Add({ CVarName, CVarValue });
	}
	if (!SetUpWithFloor(Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId LargeBody = Host.SpawnBody(MakeRestingBodyParams(Mode, -1000.0));
	const FNetPhysBodyId SmallBody = Host.SpawnBody(MakeRestingBodyParams(Mode, 1000.0));
	if (!TickUntilReady(30))
	{
		return false;
	}
	/** The frame after the displaced one is the first whose row starts from the moved body. */
	const int32 DisplaceFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::GetClientWorldIndex(OwnerClient));
	const int32 NumResimsBefore = CountOwnerResims();
	Fixture.DisplaceOnClient(LargeBody, OwnerClient, FVector(LargeCm, 0.0, 0.0));
	Fixture.DisplaceOnClient(SmallBody, OwnerClient, FVector(SmallCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(NumFramesToConverge + 30);
	OutLargeFrames = CountFramesToConverge(LargeBody, DisplaceFrame + 1, NumFramesToConverge);
	OutSmallFrames = CountFramesToConverge(SmallBody, DisplaceFrame + 1, NumFramesToConverge);
	const int32 NumResims = CountOwnerResims() - NumResimsBefore;
	RecorderHash.Add(NumResims);
	return Check(TEXT("Setup.NoResim"), NumResims == 0, FString::Printf(TEXT("the owner resimulated %d times for bodies that are not in Resimulation (none expected)"), NumResims));
}

void FNetPhysFlowModesMoreSpec::RunWithCustomReplication(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TSharedRef<UE::NetPhysics::Tests::Private::FNetPhysReplicationCounts>& Counts)
{
	using namespace UE::NetPhysics::Tests;

	if (!SetUpWithFloor(MakeFixtureOptions(Context)))
	{
		return;
	}
	IHost& Host = Fixture.GetHost();
	const FNetPhysBodyId ResimBody = Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::Resimulation, -600.0));
	const FNetPhysBodyId InterpolatedBody = Host.SpawnBody(MakeRestingBodyParams(EPhysicsReplicationMode::PredictiveInterpolation, 600.0));
	if (!TickUntilReady(30))
	{
		return;
	}
	const int32 OwnerWorld = FNetPhysFixture::GetClientWorldIndex(OwnerClient);
	const int32 BaseServerFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex);
	LogValue(TEXT("ReplicationObjectsCreated"), Counts->NumCreated);
	LogValue(TEXT("TargetsBeforeDisplacement"), Counts->NumTargets);
	Check(TEXT("MOD-12.1"), Counts->NumCreated >= Fixture.NumWorlds() && Counts->NumTargets > 0,
		FString::Printf(TEXT("the installed factory made %d replication objects for %d worlds (at least one each expected) and they were given %d targets so far (some expected)"), Counts->NumCreated, Fixture.NumWorlds(), Counts->NumTargets));

	const int32 NumResimsBefore = CountOwnerResims();
	Fixture.DisplaceOnClient(InterpolatedBody, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(NumFramesToConverge);
	const int32 NumResimsForInterpolated = CountOwnerResims() - NumResimsBefore;
	Fixture.DisplaceOnClient(ResimBody, OwnerClient, FVector(DisplacementCm, 0.0, 0.0));
	Fixture.TickPhysicsFrames(60);
	const int32 NumResimsForResimulation = CountOwnerResims() - NumResimsBefore - NumResimsForInterpolated;
	const double ResimErrorCm = MeasureErrorNow(ResimBody, OwnerWorld);
	const double InterpolatedErrorCm = MeasureErrorNow(InterpolatedBody, OwnerWorld);
	LogValue(TEXT("OwnerErrorCm.Resimulation"), ResimErrorCm);
	LogValue(TEXT("OwnerErrorCm.PredictiveInterpolation"), InterpolatedErrorCm);
	Check(TEXT("MOD-12.2"), ResimErrorCm <= ToleranceCm && InterpolatedErrorCm <= ToleranceCm && NumResimsForInterpolated == 0 && NumResimsForResimulation == 1,
		FString::Printf(TEXT("under the pass-through subclass the stock behaviour holds: the Resimulation body ends %.3f cm from the server after %d resimulations (one expected), the PredictiveInterpolation body %.3f cm after %d (none expected); tolerance %.1f cm"), ResimErrorCm, NumResimsForResimulation, InterpolatedErrorCm, NumResimsForInterpolated, ToleranceCm));
	const int32 PingDependentBodies[] = { InterpolatedBody.Index };
	Fixture.GetRecorder().AddRowsToHash(RecorderHash, BaseServerFrame, PingDependentBodies);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
