// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/ChaosScene.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/EngineTypes.h"
#include "Engine/World.h"
#include "GameFramework/WorldSettings.h"
#include "Logging/LogVerbosity.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "ServerPhysicsCatchUpSubsystem.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitMathCatchUp
{
	/** The catch-up console variables of a scenario at the values the engine initialises them to, with the switch on; the client dilation minimum is the baseline's. */
	struct FCatchUpSettings
	{
		bool bEnabled = true;
		float MaxDebtMs = 500.0f;
		int32 MaxExtraStepsPerFrame = 2;
		float MaxDeltaTimeScale = 4.0f;
		bool bCreditClientTimeDilation = true;
		float ClientDilationMin = 0.75f;
	};

	/** The public state of the server's subsystem around one server frame, and the steps its solver ran in it. */
	struct FCatchUpSample
	{
		bool bValid = false;
		double DebtBefore = 0.0;
		float ScaleBefore = 1.0f;
		double DebtSeconds = 0.0;
		bool bLockedDown = false;
		float Scale = 1.0f;
		int32 Steps = 0;
		float WorldDeltaSeconds = 0.0f;
		double AppDeltaSeconds = 0.0;
	};

	/** What the catch-up rules give after each server frame, from the settings and the frame times a scenario feeds in. */
	struct FCatchUpModel
	{
		FCatchUpSettings Settings;
		double StepSeconds = 0.0;
		double MinFrameSeconds = 0.0;
		double MaxFrameSeconds = 0.0;
		double DebtSeconds = 0.0;
		bool bLockedDown = false;
		/** The scale the frame leaves on the scene; the next frame's physics time is multiplied by it. */
		double Scale = 1.0;
		double ClampedSeconds = 0.0;

		void TickFrame(float FrameSeconds)
		{
			const double UnclampedSeconds = FrameSeconds;
			ClampedSeconds = FMath::Clamp(UnclampedSeconds, MinFrameSeconds, MaxFrameSeconds);
			if (!Settings.bEnabled)
			{
				DebtSeconds = 0.0;
				bLockedDown = false;
				Scale = 1.0;
				return;
			}

			/** The scale of the frame before repaid its share on this frame's clamped time, and the clients' dilation is credited while there is debt. */
			const double ServerRepaidSeconds = FMath::Max(0.0, ClampedSeconds * (Scale - 1.0));
			const double ClientCreditSeconds = (Settings.bCreditClientTimeDilation && DebtSeconds > 0.0) ? ClampedSeconds * FMath::Max(0.0, 1.0 - static_cast<double>(Settings.ClientDilationMin)) : 0.0;
			if (ServerRepaidSeconds + ClientCreditSeconds > 0.0)
			{
				DebtSeconds -= ServerRepaidSeconds + ClientCreditSeconds;
				/** In exact arithmetic a repayment of all the debt leaves none; a remainder below a nanosecond is rounding. */
				DebtSeconds = DebtSeconds < 1.0e-9 ? 0.0 : DebtSeconds;
				bLockedDown = bLockedDown && DebtSeconds > 0.0;
			}

			/** Dropped time joins the debt unless locked down; at the cap the debt locks down. */
			const double MaxDebtSeconds = static_cast<double>(FMath::Max(0.0f, Settings.MaxDebtMs)) / 1000.0;
			const double DroppedSeconds = FMath::Max(0.0, UnclampedSeconds - ClampedSeconds);
			const bool bDroppedTime = DroppedSeconds > UE_DOUBLE_KINDA_SMALL_NUMBER;
			if (bDroppedTime && !bLockedDown)
			{
				DebtSeconds += DroppedSeconds;
				if (DebtSeconds >= MaxDebtSeconds)
				{
					DebtSeconds = MaxDebtSeconds;
					bLockedDown = true;
				}
			}

			/** A frame that dropped no time repays up to the extra steps, as a scale on the next frame's time. */
			Scale = 1.0;
			if (!bDroppedTime && DebtSeconds > 0.0 && ClampedSeconds > 0.0)
			{
				const double RepaySeconds = FMath::Min(DebtSeconds, static_cast<double>(FMath::Max(0, Settings.MaxExtraStepsPerFrame)) * StepSeconds);
				Scale = FMath::Clamp(1.0 + RepaySeconds / ClampedSeconds, 1.0, FMath::Max(1.0, static_cast<double>(Settings.MaxDeltaTimeScale)));
			}
		}
	};

	/** Puts the app clock's frame delta back when a case ends. */
	struct FScopedAppDeltaTime
	{
		FScopedAppDeltaTime()
			: SavedSeconds(FApp::GetDeltaTime())
		{
		}

		~FScopedAppDeltaTime()
		{
			FApp::SetDeltaTime(SavedSeconds);
		}

		FScopedAppDeltaTime(const FScopedAppDeltaTime&) = delete;
		FScopedAppDeltaTime& operator=(const FScopedAppDeltaTime&) = delete;

	private:
		double SavedSeconds = 0.0;
	};
}

/** Unit.Math: the debt, the lock-down and the scene scale of the subsystem that lets a dedicated server catch up physics time a clamped frame dropped. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathCatchUpSpec, "Unit.Math", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up and reads the frame time clamps of the server's world; checks under Id that the world is one the subsystem acts in. */
	bool SetUpCatchUp(const TCHAR* Id, bool bFixedStep);
	/** Sets the catch-up console variables; checks under Id that every one took. */
	bool ApplySettings(const TCHAR* Id, const UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSettings& Settings);
	/** One server frame of FrameSeconds of real time: the app clock holds the delta, as the engine loop leaves it, and the world ticks with it. */
	UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSample TickServerFrame(float FrameSeconds);
	/** Advances the model and the server by one frame and checks the subsystem against the model under Id, and the steps of a frame that follows a whole scale under StepsId. */
	UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSample RunFrame(const TCHAR* Id, const TCHAR* StepsId, const TCHAR* What, float FrameSeconds, UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpModel& Model);
	UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpModel MakeModel(const UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSettings& Settings) const;
	/** From a subsystem cleared by a frame with the switch off: two frames on time, one that drops DropSeconds and NumFramesAfter on time, each checked against the model. Returns the samples from the dropping frame on; empty when the scenario could not start. */
	TArray<UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSample> RunHitchScenario(const TCHAR* Id, const TCHAR* StepsId, const UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSettings& Settings, float DropSeconds, int32 NumFramesAfter);
	/** The length of a frame that drops DropSeconds: the largest frame time the world accepts plus the drop. */
	float GetHitchSeconds(float DropSeconds) const
	{
		return MaxFrameSeconds + DropSeconds;
	}

	static constexpr double DebtTolerance = 1.0e-6;
	static constexpr double HandDebtTolerance = 1.0e-5;
	static constexpr float ScaleTolerance = 1.0e-4f;
	static constexpr const TCHAR* DebugLogWording = TEXT("[ServerCatchUp] Unclamped=");

	float StepSeconds = 0.0f;
	float MinFrameSeconds = 0.0f;
	float MaxFrameSeconds = 0.0f;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitMathCatchUpSpec)

void FNetPhysUnitMathCatchUpSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathCatchUp;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-MAT-05 Catch-up acts only when enabled on a dedicated server"), [this]()
	{
		const FScopedAppDeltaTime RestoreAppDeltaTime;
		if (!SetUpCatchUp(TEXT("U-MAT-05.1"), /*bFixedStep*/ true))
		{
			return;
		}
		const float DropSeconds = 0.2f;
		const float HitchSeconds = GetHitchSeconds(DropSeconds);
		const double DroppedSeconds = static_cast<double>(HitchSeconds) - static_cast<double>(MaxFrameSeconds);

		/** Switched off, which is how the engine starts: a frame that drops time leaves no debt and no scale. */
		FCatchUpSettings Disabled;
		Disabled.bEnabled = false;
		if (!ApplySettings(TEXT("U-MAT-05.2"), Disabled))
		{
			return;
		}
		const float DisabledFrames[] = { StepSeconds, StepSeconds, HitchSeconds, StepSeconds, StepSeconds };
		bool bIdleThroughout = true;
		FCatchUpSample DisabledHitch;
		for (const float FrameSeconds : DisabledFrames)
		{
			const FCatchUpSample Sample = TickServerFrame(FrameSeconds);
			bIdleThroughout &= Sample.bValid && Sample.DebtSeconds == 0.0 && !Sample.bLockedDown && Sample.Scale == 1.0f;
			DisabledHitch = (FrameSeconds == HitchSeconds) ? Sample : DisabledHitch;
		}
		Check(TEXT("U-MAT-05.3"), DisabledHitch.AppDeltaSeconds == static_cast<double>(HitchSeconds) && DisabledHitch.WorldDeltaSeconds == MaxFrameSeconds,
			FString::Printf(TEXT("the frame meant to drop %.4f s: the app clock held %.6f s after it (set to %.6f) and the server's world ticked %.6f s (the clamp is %.6f)"),
				DropSeconds, DisabledHitch.AppDeltaSeconds, HitchSeconds, DisabledHitch.WorldDeltaSeconds, MaxFrameSeconds));
		Check(TEXT("U-MAT-05.4"), bIdleThroughout,
			FString::Printf(TEXT("with the switch off a frame that dropped %.4f s left debt %.6f s, lock-down %d and scale %.4f on that frame; expected no debt, no lock-down and scale 1 on every frame"),
				DropSeconds, DisabledHitch.DebtSeconds, DisabledHitch.bLockedDown ? 1 : 0, DisabledHitch.Scale));

		/** Switched on: the server's subsystem books the dropped time; the clients' saw the same app clock against a short tick and book nothing. */
		if (!ApplySettings(TEXT("U-MAT-05.5"), FCatchUpSettings()))
		{
			return;
		}
		TickServerFrame(StepSeconds);
		const FCatchUpSample EnabledHitch = TickServerFrame(HitchSeconds);
		Check(TEXT("U-MAT-05.6"), EnabledHitch.bValid && FMath::IsNearlyEqual(EnabledHitch.DebtSeconds, DroppedSeconds, DebtTolerance) && !EnabledHitch.bLockedDown,
			FString::Printf(TEXT("with the switch on a frame that dropped %.6f s left debt %.6f s and lock-down %d on the server; expected the dropped time as debt and no lock-down"), DroppedSeconds, EnabledHitch.DebtSeconds, EnabledHitch.bLockedDown ? 1 : 0));
		bool bClientsIdle = Fixture.NumClients() > 0;
		double ClientDebtSeconds = 0.0;
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const UWorld* ClientWorld = Fixture.GetClientWorld(ClientIndex);
			const UServerPhysicsCatchUpSubsystem* ClientSubsystem = ClientWorld ? ClientWorld->GetSubsystem<UServerPhysicsCatchUpSubsystem>() : nullptr;
			bClientsIdle &= ClientSubsystem != nullptr && ClientSubsystem->GetDebtSeconds() == 0.0 && !ClientSubsystem->IsLockedDown();
			ClientDebtSeconds = ClientSubsystem ? FMath::Max(ClientDebtSeconds, ClientSubsystem->GetDebtSeconds()) : ClientDebtSeconds;
		}
		Check(TEXT("U-MAT-05.7"), bClientsIdle, FString::Printf(TEXT("a client world's subsystem holds debt %.6f s after the app clock showed %.4f s against its own tick of %.4f s; expected the subsystem to act on the dedicated server only"), ClientDebtSeconds, HitchSeconds, StepSeconds));

		/** Switching off while a repayment runs clears the debt and puts the scale back. */
		const FCatchUpSample Repaying = TickServerFrame(StepSeconds);
		Check(TEXT("U-MAT-05.8"), Repaying.bValid && Repaying.Scale > 1.0f && Repaying.DebtSeconds > 0.0,
			FString::Printf(TEXT("the frame after the drop left scale %.4f and debt %.6f s; expected a scale above 1 and debt left, for the switch-off to clear"), Repaying.Scale, Repaying.DebtSeconds));
		ApplySettings(TEXT("U-MAT-05.9"), Disabled);
		const FCatchUpSample SwitchedOff = TickServerFrame(StepSeconds);
		Check(TEXT("U-MAT-05.10"), SwitchedOff.bValid && SwitchedOff.DebtSeconds == 0.0 && !SwitchedOff.bLockedDown && SwitchedOff.Scale == 1.0f,
			FString::Printf(TEXT("switched off while repaying: debt %.6f s, lock-down %d, scale %.4f; expected 0, no lock-down and 1"), SwitchedOff.DebtSeconds, SwitchedOff.bLockedDown ? 1 : 0, SwitchedOff.Scale));

		/** The same for a lock-down: a drop above the cap of 500 ms locks, switching off unlocks. */
		ApplySettings(TEXT("U-MAT-05.11"), FCatchUpSettings());
		TickServerFrame(StepSeconds);
		const FCatchUpSample Locked = TickServerFrame(GetHitchSeconds(0.6f));
		Check(TEXT("U-MAT-05.12"), Locked.bValid && Locked.bLockedDown && FMath::IsNearlyEqual(Locked.DebtSeconds, 0.5, DebtTolerance),
			FString::Printf(TEXT("a frame that dropped 0.6 s left debt %.6f s and lock-down %d; expected the cap of 0.5 s and a lock-down, for the switch-off to clear"), Locked.DebtSeconds, Locked.bLockedDown ? 1 : 0));
		ApplySettings(TEXT("U-MAT-05.13"), Disabled);
		const FCatchUpSample Unlocked = TickServerFrame(StepSeconds);
		Check(TEXT("U-MAT-05.14"), Unlocked.bValid && Unlocked.DebtSeconds == 0.0 && !Unlocked.bLockedDown && Unlocked.Scale == 1.0f,
			FString::Printf(TEXT("switched off while locked down: debt %.6f s, lock-down %d, scale %.4f; expected 0, no lock-down and 1"), Unlocked.DebtSeconds, Unlocked.bLockedDown ? 1 : 0, Unlocked.Scale));
	});

	Case(TEXT("U-MAT-05 Catch-up debt and extra steps after one hitch"), [this]()
	{
		const FScopedAppDeltaTime RestoreAppDeltaTime;
		if (!SetUpCatchUp(TEXT("U-MAT-05.15"), /*bFixedStep*/ true))
		{
			return;
		}
		/** Without the client credit the debt moves in whole steps: 0.2 s are six steps of 1/30 s, repaid two a frame. */
		FCatchUpSettings NoCredit;
		NoCredit.bCreditClientTimeDilation = false;
		const float DropSeconds = 0.2f;
		const double DroppedSeconds = static_cast<double>(GetHitchSeconds(DropSeconds)) - static_cast<double>(MaxFrameSeconds);
		const double Step = StepSeconds;
		const int32 NumFramesAfter = 8;
		const TArray<FCatchUpSample> Samples = RunHitchScenario(TEXT("U-MAT-05.16"), TEXT("U-MAT-05.17"), NoCredit, DropSeconds, NumFramesAfter);
		if (!Check(TEXT("U-MAT-05.18"), Samples.Num() == 1 + NumFramesAfter, FString::Printf(TEXT("the scenario ran %d of %d frames"), Samples.Num(), 1 + NumFramesAfter)))
		{
			return;
		}
		LogValue(TEXT("StepsInDroppingFrame"), Samples[0].Steps);
		LogValue(TEXT("DebtAfterDropSeconds"), Samples[0].DebtSeconds);

		Check(TEXT("U-MAT-05.19"), FMath::IsNearlyEqual(Samples[0].DebtSeconds, 0.2, HandDebtTolerance) && FMath::IsNearlyEqual(Samples[0].DebtSeconds, DroppedSeconds, DebtTolerance) && !Samples[0].bLockedDown && Samples[0].Scale == 1.0f,
			FString::Printf(TEXT("the dropping frame left debt %.6f s, lock-down %d and scale %.4f; expected the dropped %.6f s (0.2 s by hand), no lock-down and scale 1, since a frame that dropped time repays nothing"),
				Samples[0].DebtSeconds, Samples[0].bLockedDown ? 1 : 0, Samples[0].Scale, DroppedSeconds));
		Check(TEXT("U-MAT-05.20"), Samples[1].Scale == 3.0f && FMath::IsNearlyEqual(Samples[1].DebtSeconds, DroppedSeconds, DebtTolerance) && Samples[1].Steps == 1,
			FString::Printf(TEXT("the first frame on time left scale %.6f and debt %.6f s and ran %d steps; expected scale 3 (two extra steps on a frame of one step), the debt untouched and one step, since the scale applies to the next frame"),
				Samples[1].Scale, Samples[1].DebtSeconds, Samples[1].Steps));
		Check(TEXT("U-MAT-05.21"), Samples[2].Steps == 3 && Samples[3].Steps == 3 && Samples[4].Steps == 3,
			FString::Printf(TEXT("the three frames under scale 3 ran %d, %d and %d steps; expected 3 each"), Samples[2].Steps, Samples[3].Steps, Samples[4].Steps));
		Check(TEXT("U-MAT-05.22"), FMath::IsNearlyEqual(Samples[2].DebtSeconds, DroppedSeconds - 2.0 * Step, DebtTolerance) && FMath::IsNearlyEqual(Samples[3].DebtSeconds, DroppedSeconds - 4.0 * Step, DebtTolerance) && Samples[4].DebtSeconds <= DebtTolerance,
			FString::Printf(TEXT("the debt after the three frames under scale 3 is %.6f, %.6f and %.6f s; expected two steps of %.6f s less each frame, down to 0"), Samples[2].DebtSeconds, Samples[3].DebtSeconds, Samples[4].DebtSeconds, Step));

		int32 NumExtraSteps = 0;
		for (int32 Index = 1; Index < Samples.Num(); ++Index)
		{
			NumExtraSteps += Samples[Index].Steps - 1;
		}
		const FCatchUpSample& Last = Samples.Last();
		LogValue(TEXT("ExtraSteps"), NumExtraSteps);
		Check(TEXT("U-MAT-05.23"), NumExtraSteps == 6 && NumExtraSteps == FMath::RoundToInt32(DroppedSeconds / Step) && Last.DebtSeconds == 0.0 && Last.Scale == 1.0f && !Last.bLockedDown,
			FString::Printf(TEXT("the %d frames on time ran %d steps more than one each and ended with debt %.9f s and scale %.6f; expected 6 extra steps, the dropped %.6f s in steps of %.6f s, and then no debt and scale 1"),
				NumFramesAfter, NumExtraSteps, Last.DebtSeconds, Last.Scale, DroppedSeconds, Step));
	});

	Case(TEXT("U-MAT-05 Catch-up lock-down at the debt cap"), [this]()
	{
		const FScopedAppDeltaTime RestoreAppDeltaTime;
		if (!SetUpCatchUp(TEXT("U-MAT-05.24"), /*bFixedStep*/ true))
		{
			return;
		}
		FCatchUpSettings NoCredit;
		NoCredit.bCreditClientTimeDilation = false;
		if (!ApplySettings(TEXT("U-MAT-05.25"), NoCredit))
		{
			return;
		}
		const TCHAR* ModelId = TEXT("U-MAT-05.26");
		const TCHAR* StepsId = TEXT("U-MAT-05.27");
		FCatchUpModel Model = MakeModel(NoCredit);
		RunFrame(ModelId, StepsId, TEXT("a frame on time"), StepSeconds, Model);
		RunFrame(ModelId, StepsId, TEXT("a frame on time"), StepSeconds, Model);

		/** Drops below the cap of 500 ms add up; the fourth drop of 150 ms crosses it. */
		const float SmallDropSeconds = 0.15f;
		const double SmallDroppedSeconds = static_cast<double>(GetHitchSeconds(SmallDropSeconds)) - static_cast<double>(MaxFrameSeconds);
		const FCatchUpSample FirstDrop = RunFrame(ModelId, StepsId, TEXT("the first drop of 150 ms"), GetHitchSeconds(SmallDropSeconds), Model);
		const FCatchUpSample SecondDrop = RunFrame(ModelId, StepsId, TEXT("the second drop of 150 ms"), GetHitchSeconds(SmallDropSeconds), Model);
		const FCatchUpSample ThirdDrop = RunFrame(ModelId, StepsId, TEXT("the third drop of 150 ms"), GetHitchSeconds(SmallDropSeconds), Model);
		Check(TEXT("U-MAT-05.28"), FMath::IsNearlyEqual(FirstDrop.DebtSeconds, SmallDroppedSeconds, DebtTolerance) && FMath::IsNearlyEqual(SecondDrop.DebtSeconds, 2.0 * SmallDroppedSeconds, DebtTolerance)
			&& FMath::IsNearlyEqual(ThirdDrop.DebtSeconds, 0.45, HandDebtTolerance) && !FirstDrop.bLockedDown && !SecondDrop.bLockedDown && !ThirdDrop.bLockedDown,
			FString::Printf(TEXT("three frames in a row that dropped %.6f s each left debt %.6f, %.6f and %.6f s with lock-down %d, %d, %d; expected the drops to add up to 0.45 s without a lock-down"),
				SmallDroppedSeconds, FirstDrop.DebtSeconds, SecondDrop.DebtSeconds, ThirdDrop.DebtSeconds, FirstDrop.bLockedDown ? 1 : 0, SecondDrop.bLockedDown ? 1 : 0, ThirdDrop.bLockedDown ? 1 : 0));
		const FCatchUpSample FourthDrop = RunFrame(ModelId, StepsId, TEXT("the fourth drop of 150 ms"), GetHitchSeconds(SmallDropSeconds), Model);
		Check(TEXT("U-MAT-05.29"), FourthDrop.bLockedDown && FMath::IsNearlyEqual(FourthDrop.DebtSeconds, 0.5, DebtTolerance) && FourthDrop.Scale == 1.0f,
			FString::Printf(TEXT("the fourth drop, which would make 0.6 s, left debt %.6f s, lock-down %d and scale %.4f; expected the cap of 0.5 s, a lock-down and scale 1"), FourthDrop.DebtSeconds, FourthDrop.bLockedDown ? 1 : 0, FourthDrop.Scale));

		/** Time dropped while locked down is discarded. */
		const FCatchUpSample LockedDrop = RunFrame(ModelId, StepsId, TEXT("a drop of 200 ms while locked down"), GetHitchSeconds(0.2f), Model);
		Check(TEXT("U-MAT-05.30"), LockedDrop.bLockedDown && FMath::IsNearlyEqual(LockedDrop.DebtSeconds, 0.5, DebtTolerance),
			FString::Printf(TEXT("a frame that dropped 0.2 s while locked down left debt %.6f s and lock-down %d; expected the debt to stay at 0.5 s and the lock-down to hold"), LockedDrop.DebtSeconds, LockedDrop.bLockedDown ? 1 : 0));

		/** The lock-down holds until the debt is repaid in full: 0.5 s are fifteen steps, two a frame from the second frame on. */
		const int32 NumRepayFrames = 13;
		int32 FramesToRepay = INDEX_NONE;
		int32 NumLockedWithDebt = 0;
		int32 NumFramesWithDebt = 0;
		bool bUnlockedWithoutDebt = true;
		for (int32 Frame = 1; Frame <= NumRepayFrames; ++Frame)
		{
			const FCatchUpSample Sample = RunFrame(ModelId, StepsId, TEXT("a frame on time while repaying the cap"), StepSeconds, Model);
			const bool bHasDebt = Sample.DebtSeconds > DebtTolerance;
			NumFramesWithDebt += bHasDebt ? 1 : 0;
			NumLockedWithDebt += (bHasDebt && Sample.bLockedDown) ? 1 : 0;
			bUnlockedWithoutDebt &= Sample.DebtSeconds > 0.0 || !Sample.bLockedDown;
			FramesToRepay = (FramesToRepay == INDEX_NONE && !bHasDebt) ? Frame : FramesToRepay;
		}
		LogValue(TEXT("FramesToRepayCap"), FramesToRepay);
		Check(TEXT("U-MAT-05.31"), FramesToRepay == 9 && NumFramesWithDebt == 8 && NumLockedWithDebt == NumFramesWithDebt && bUnlockedWithoutDebt,
			FString::Printf(TEXT("the cap was repaid after %d frames on time; %d frames ended with debt and %d of them locked down; unlocked once without debt: %d. Expected 9 frames, a lock-down on each of the 8 with debt, and none after"),
				FramesToRepay, NumFramesWithDebt, NumLockedWithDebt, bUnlockedWithoutDebt ? 1 : 0));

		/** A cap of 100 ms: one drop of 200 ms locks at 100 ms. */
		FCatchUpSettings SmallCap = NoCredit;
		SmallCap.MaxDebtMs = 100.0f;
		const TArray<FCatchUpSample> SmallCapSamples = RunHitchScenario(TEXT("U-MAT-05.33"), TEXT("U-MAT-05.34"), SmallCap, 0.2f, 4);
		Check(TEXT("U-MAT-05.35"), SmallCapSamples.Num() == 5 && SmallCapSamples[0].bLockedDown && FMath::IsNearlyEqual(SmallCapSamples[0].DebtSeconds, 0.1, HandDebtTolerance),
			FString::Printf(TEXT("with a cap of 100 ms a frame that dropped 0.2 s left debt %.6f s and lock-down %d (%d frames ran); expected 0.1 s and a lock-down"),
				SmallCapSamples.Num() > 0 ? SmallCapSamples[0].DebtSeconds : -1.0, (SmallCapSamples.Num() > 0 && SmallCapSamples[0].bLockedDown) ? 1 : 0, SmallCapSamples.Num()));

		/** The engine's values, client credit included: one drop of 600 ms locks at the cap, the lock-down ends with the debt, and a drop after it counts. */
		const int32 NumFramesAfter = 12;
		const TArray<FCatchUpSample> Defaults = RunHitchScenario(TEXT("U-MAT-05.69"), TEXT("U-MAT-05.70"), FCatchUpSettings(), 0.6f, NumFramesAfter);
		if (Check(TEXT("U-MAT-05.71"), Defaults.Num() == 1 + NumFramesAfter && Defaults[0].bLockedDown && FMath::IsNearlyEqual(Defaults[0].DebtSeconds, 0.5, DebtTolerance) && Defaults[1].bLockedDown
			&& Defaults.Last().DebtSeconds == 0.0 && !Defaults.Last().bLockedDown && Defaults.Last().Scale == 1.0f,
			FString::Printf(TEXT("with the engine's values a frame that dropped 0.6 s left debt %.6f s and lock-down %d, and %d frames on time later the debt is %.9f s with lock-down %d (%d frames ran); expected the cap of 0.5 s with a lock-down, then no debt and no lock-down"),
				Defaults.Num() > 0 ? Defaults[0].DebtSeconds : -1.0, (Defaults.Num() > 0 && Defaults[0].bLockedDown) ? 1 : 0, NumFramesAfter, Defaults.Num() > 0 ? Defaults.Last().DebtSeconds : -1.0, (Defaults.Num() > 0 && Defaults.Last().bLockedDown) ? 1 : 0, Defaults.Num())))
		{
			const FCatchUpSample DropAfterRepay = TickServerFrame(GetHitchSeconds(0.2f));
			Check(TEXT("U-MAT-05.72"), DropAfterRepay.bValid && !DropAfterRepay.bLockedDown && FMath::IsNearlyEqual(DropAfterRepay.DebtSeconds, 0.2, HandDebtTolerance),
				FString::Printf(TEXT("with the engine's values a frame that dropped 0.2 s after the cap was repaid left debt %.6f s and lock-down %d; expected 0.2 s and no lock-down"), DropAfterRepay.DebtSeconds, DropAfterRepay.bLockedDown ? 1 : 0));
		}
	});

	Case(TEXT("U-MAT-05b Catch-up lock-down ends without the client credit"), [this]()
	{
		const FScopedAppDeltaTime RestoreAppDeltaTime;
		if (!SetUpCatchUp(TEXT("U-MAT-05b.1"), /*bFixedStep*/ true))
		{
			return;
		}
		FCatchUpSettings NoCredit;
		NoCredit.bCreditClientTimeDilation = false;
		if (!ApplySettings(TEXT("U-MAT-05b.2"), NoCredit))
		{
			return;
		}
		const TCHAR* ModelId = TEXT("U-MAT-05b.3");
		const TCHAR* StepsId = TEXT("U-MAT-05b.4");
		FCatchUpModel Model = MakeModel(NoCredit);
		RunFrame(ModelId, StepsId, TEXT("a frame on time"), StepSeconds, Model);
		const FCatchUpSample Locked = RunFrame(ModelId, StepsId, TEXT("a drop of 600 ms"), GetHitchSeconds(0.6f), Model);
		if (!Check(TEXT("U-MAT-05b.5"), Locked.bLockedDown && FMath::IsNearlyEqual(Locked.DebtSeconds, 0.5, DebtTolerance),
			FString::Printf(TEXT("a frame that dropped 0.6 s left debt %.6f s and lock-down %d; expected the cap of 0.5 s and a lock-down, for the repayment to end"), Locked.DebtSeconds, Locked.bLockedDown ? 1 : 0)))
		{
			return;
		}

		/** Fifteen steps at two a frame are repaid on the ninth frame on time; four more frames leave room for a remainder. */
		FCatchUpSample Repaid;
		for (int32 Frame = 1; Frame <= 13; ++Frame)
		{
			Repaid = RunFrame(ModelId, StepsId, TEXT("a frame on time while repaying the cap"), StepSeconds, Model);
		}
		LogValue(TEXT("DebtRemainderSeconds"), Repaid.DebtSeconds);
		LogValue(TEXT("LockedDownAfterRepayment"), Repaid.bLockedDown ? 1.0 : 0.0);
		LogValue(TEXT("ScaleAfterRepayment"), Repaid.Scale);
		Check(TEXT("U-MAT-05b.6"), Repaid.bValid && Repaid.DebtSeconds == 0.0 && !Repaid.bLockedDown,
			FString::Printf(TEXT("13 frames on time after the cap was reached the debt is %.12f s with lock-down %d and scale %.9f; expected the debt repaid in full and the lock-down ended"), Repaid.DebtSeconds, Repaid.bLockedDown ? 1 : 0, Repaid.Scale));

		/** Once the debt is repaid, dropped time counts again. */
		const FCatchUpSample DropAfterRepay = RunFrame(ModelId, StepsId, TEXT("a drop of 200 ms after the cap was repaid"), GetHitchSeconds(0.2f), Model);
		Check(TEXT("U-MAT-05b.7"), DropAfterRepay.bValid && !DropAfterRepay.bLockedDown && FMath::IsNearlyEqual(DropAfterRepay.DebtSeconds, 0.2, HandDebtTolerance),
			FString::Printf(TEXT("a frame that dropped 0.2 s after the cap was repaid left debt %.9f s and lock-down %d; expected 0.2 s and no lock-down"), DropAfterRepay.DebtSeconds, DropAfterRepay.bLockedDown ? 1 : 0));
	});

	Case(TEXT("U-MAT-05 Catch-up repayment per setting"), [this]()
	{
		const FScopedAppDeltaTime RestoreAppDeltaTime;
		if (!SetUpCatchUp(TEXT("U-MAT-05.36"), /*bFixedStep*/ true))
		{
			return;
		}
		const float DropSeconds = 0.2f;
		const double DroppedSeconds = static_cast<double>(GetHitchSeconds(DropSeconds)) - static_cast<double>(MaxFrameSeconds);
		const double Step = StepSeconds;
		const int32 NumFramesAfter = 8;

		/** The engine's values: each frame with debt credits a quarter of its time for the clients' dilation minimum of 0.75, so the third repayment is a part of a frame. */
		const TArray<FCatchUpSample> Credit = RunHitchScenario(TEXT("U-MAT-05.37"), TEXT("U-MAT-05.38"), FCatchUpSettings(), DropSeconds, NumFramesAfter);
		if (Check(TEXT("U-MAT-05.39"), Credit.Num() == 1 + NumFramesAfter, FString::Printf(TEXT("the scenario with the client credit ran %d of %d frames"), Credit.Num(), 1 + NumFramesAfter)))
		{
			LogValue(TEXT("CreditStepsUnderPartScale"), Credit[4].Steps);
			Check(TEXT("U-MAT-05.40"), FMath::IsNearlyEqual(Credit[1].DebtSeconds, DroppedSeconds - 0.25 * Step, DebtTolerance) && Credit[1].Scale == 3.0f
				&& FMath::IsNearlyEqual(Credit[2].DebtSeconds, DroppedSeconds - 2.5 * Step, DebtTolerance) && Credit[2].Scale == 3.0f
				&& FMath::IsNearlyEqual(Credit[3].DebtSeconds, DroppedSeconds - 4.75 * Step, DebtTolerance) && FMath::IsNearlyEqual(Credit[3].Scale, 2.25f, ScaleTolerance)
				&& Credit[4].DebtSeconds == 0.0 && Credit[4].Scale == 1.0f,
				FString::Printf(TEXT("with the client credit the debt after the four frames on time is %.6f, %.6f, %.6f and %.6f s and the scale %.4f, %.4f, %.4f and %.4f; expected %.6f s less a quarter step, then 2.25 steps less each frame down to 0, and scale 3, 3, 2.25, 1"),
					Credit[1].DebtSeconds, Credit[2].DebtSeconds, Credit[3].DebtSeconds, Credit[4].DebtSeconds, Credit[1].Scale, Credit[2].Scale, Credit[3].Scale, Credit[4].Scale, DroppedSeconds));
		}

		/** A client dilation minimum of 0.5 credits half of each frame with debt. */
		FCatchUpSettings HalfCredit;
		HalfCredit.ClientDilationMin = 0.5f;
		const TArray<FCatchUpSample> Half = RunHitchScenario(TEXT("U-MAT-05.41"), TEXT("U-MAT-05.42"), HalfCredit, DropSeconds, NumFramesAfter);
		Check(TEXT("U-MAT-05.43"), Half.Num() == 1 + NumFramesAfter && FMath::IsNearlyEqual(Half[1].DebtSeconds, DroppedSeconds - 0.5 * Step, DebtTolerance) && FMath::IsNearlyEqual(Half[2].DebtSeconds, DroppedSeconds - 3.0 * Step, DebtTolerance),
			FString::Printf(TEXT("with a client dilation minimum of 0.5 the debt after the first two frames on time is %.6f and %.6f s; expected %.6f s less half a step, then 2.5 steps less"),
				Half.Num() > 2 ? Half[1].DebtSeconds : -1.0, Half.Num() > 2 ? Half[2].DebtSeconds : -1.0, DroppedSeconds));

		/** One extra step a frame: scale 2, one step of debt a frame. */
		FCatchUpSettings OneExtraStep;
		OneExtraStep.bCreditClientTimeDilation = false;
		OneExtraStep.MaxExtraStepsPerFrame = 1;
		const TArray<FCatchUpSample> One = RunHitchScenario(TEXT("U-MAT-05.44"), TEXT("U-MAT-05.45"), OneExtraStep, DropSeconds, NumFramesAfter);
		Check(TEXT("U-MAT-05.46"), One.Num() == 1 + NumFramesAfter && One[1].Scale == 2.0f && One[2].Steps == 2 && FMath::IsNearlyEqual(One[2].DebtSeconds, DroppedSeconds - Step, DebtTolerance) && FMath::IsNearlyEqual(One[5].DebtSeconds, DroppedSeconds - 4.0 * Step, DebtTolerance),
			FString::Printf(TEXT("with one extra step a frame the first frame on time left scale %.4f, the second ran %d steps and left debt %.6f s, the fifth left %.6f s; expected scale 2, 2 steps, and one step of debt less a frame from %.6f s"),
				One.Num() > 5 ? One[1].Scale : -1.0f, One.Num() > 5 ? One[2].Steps : -1, One.Num() > 5 ? One[2].DebtSeconds : -1.0, One.Num() > 5 ? One[5].DebtSeconds : -1.0, DroppedSeconds));

		/** No extra step: nothing is repaid, the debt stands. */
		FCatchUpSettings NoExtraStep;
		NoExtraStep.bCreditClientTimeDilation = false;
		NoExtraStep.MaxExtraStepsPerFrame = 0;
		const TArray<FCatchUpSample> None = RunHitchScenario(TEXT("U-MAT-05.47"), TEXT("U-MAT-05.48"), NoExtraStep, DropSeconds, NumFramesAfter);
		Check(TEXT("U-MAT-05.49"), None.Num() == 1 + NumFramesAfter && None[1].Scale == 1.0f && None.Last().Scale == 1.0f && FMath::IsNearlyEqual(None.Last().DebtSeconds, DroppedSeconds, DebtTolerance),
			FString::Printf(TEXT("with no extra step the scale is %.4f after the first frame on time and the debt %.6f s after the last; expected scale 1 and the %.6f s dropped still owed"),
				None.Num() > 1 ? None[1].Scale : -1.0f, None.Num() > 1 ? None.Last().DebtSeconds : -1.0, DroppedSeconds));

		/** A scale ceiling of 2 holds the two extra steps to one. */
		FCatchUpSettings LowCeiling;
		LowCeiling.bCreditClientTimeDilation = false;
		LowCeiling.MaxDeltaTimeScale = 2.0f;
		const TArray<FCatchUpSample> Low = RunHitchScenario(TEXT("U-MAT-05.50"), TEXT("U-MAT-05.51"), LowCeiling, DropSeconds, NumFramesAfter);
		Check(TEXT("U-MAT-05.52"), Low.Num() == 1 + NumFramesAfter && Low[1].Scale == 2.0f && Low[2].Steps == 2 && FMath::IsNearlyEqual(Low[2].DebtSeconds, DroppedSeconds - Step, DebtTolerance),
			FString::Printf(TEXT("with a scale ceiling of 2 the first frame on time left scale %.4f, the second ran %d steps and left debt %.6f s; expected scale 2, 2 steps and one step less than %.6f s"),
				Low.Num() > 2 ? Low[1].Scale : -1.0f, Low.Num() > 2 ? Low[2].Steps : -1, Low.Num() > 2 ? Low[2].DebtSeconds : -1.0, DroppedSeconds));

		/** A ceiling below 1 counts as 1: no repayment. */
		FCatchUpSettings CeilingBelowOne;
		CeilingBelowOne.bCreditClientTimeDilation = false;
		CeilingBelowOne.MaxDeltaTimeScale = 0.5f;
		const TArray<FCatchUpSample> Below = RunHitchScenario(TEXT("U-MAT-05.53"), TEXT("U-MAT-05.54"), CeilingBelowOne, DropSeconds, NumFramesAfter);
		Check(TEXT("U-MAT-05.55"), Below.Num() == 1 + NumFramesAfter && Below[1].Scale == 1.0f && FMath::IsNearlyEqual(Below.Last().DebtSeconds, DroppedSeconds, DebtTolerance),
			FString::Printf(TEXT("with a scale ceiling of 0.5 the scale is %.4f after the first frame on time and the debt %.6f s after the last; expected scale 1 and the %.6f s dropped still owed"),
				Below.Num() > 1 ? Below[1].Scale : -1.0f, Below.Num() > 1 ? Below.Last().DebtSeconds : -1.0, DroppedSeconds));
	});

	Case(TEXT("U-MAT-05 Catch-up debug log level 1"), [this]()
	{
		const FScopedAppDeltaTime RestoreAppDeltaTime;
		if (!SetUpCatchUp(TEXT("U-MAT-05.56"), /*bFixedStep*/ true))
		{
			return;
		}
		FCatchUpSettings NoCredit;
		NoCredit.bCreditClientTimeDilation = false;
		if (!ApplySettings(TEXT("U-MAT-05.57"), NoCredit))
		{
			return;
		}
		/** Three frames with nothing to report, one that drops time and two that hold debt: level 1 logs the last three. */
		AddExpectedMessagePlain(DebugLogWording, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
		FCatchUpModel Model = MakeModel(NoCredit);
		RunFrame(TEXT("U-MAT-05.58"), TEXT("U-MAT-05.59"), TEXT("a frame on time before the log is on"), StepSeconds, Model);
		const bool bLogOn = Fixture.GetSettings().SetInt(TEXT("p.ServerCatchUp.DebugLog"), 1);
		for (int32 Frame = 0; Frame < 3; ++Frame)
		{
			RunFrame(TEXT("U-MAT-05.58"), TEXT("U-MAT-05.59"), TEXT("a frame on time with nothing to report"), StepSeconds, Model);
		}
		RunFrame(TEXT("U-MAT-05.58"), TEXT("U-MAT-05.59"), TEXT("the dropping frame"), GetHitchSeconds(0.2f), Model);
		RunFrame(TEXT("U-MAT-05.58"), TEXT("U-MAT-05.59"), TEXT("the first frame holding debt"), StepSeconds, Model);
		const FCatchUpSample SecondWithDebt = RunFrame(TEXT("U-MAT-05.58"), TEXT("U-MAT-05.59"), TEXT("the second frame holding debt"), StepSeconds, Model);
		const bool bLogOff = Fixture.GetSettings().SetInt(TEXT("p.ServerCatchUp.DebugLog"), 0);
		Check(TEXT("U-MAT-05.60"), bLogOn && bLogOff && SecondWithDebt.DebtSeconds > 0.1,
			FString::Printf(TEXT("the log level was set to 1 (%d) and back to 0 (%d), and the last logged frame still held debt %.6f s (expected over 0.1 s)"), bLogOn ? 1 : 0, bLogOff ? 1 : 0, SecondWithDebt.DebtSeconds));
		for (int32 Frame = 0; Frame < 6; ++Frame)
		{
			RunFrame(TEXT("U-MAT-05.58"), TEXT("U-MAT-05.59"), TEXT("a frame on time after the log is off"), StepSeconds, Model);
		}
	});

	Case(TEXT("U-MAT-05 Catch-up debug log level 2"), [this]()
	{
		const FScopedAppDeltaTime RestoreAppDeltaTime;
		if (!SetUpCatchUp(TEXT("U-MAT-05.61"), /*bFixedStep*/ true))
		{
			return;
		}
		FCatchUpSettings NoCredit;
		NoCredit.bCreditClientTimeDilation = false;
		if (!ApplySettings(TEXT("U-MAT-05.62"), NoCredit))
		{
			return;
		}
		/** The same six frames as under level 1: level 2 logs every one. */
		AddExpectedMessagePlain(DebugLogWording, ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 6);
		FCatchUpModel Model = MakeModel(NoCredit);
		RunFrame(TEXT("U-MAT-05.63"), TEXT("U-MAT-05.64"), TEXT("a frame on time before the log is on"), StepSeconds, Model);
		const bool bLogOn = Fixture.GetSettings().SetInt(TEXT("p.ServerCatchUp.DebugLog"), 2);
		for (int32 Frame = 0; Frame < 3; ++Frame)
		{
			RunFrame(TEXT("U-MAT-05.63"), TEXT("U-MAT-05.64"), TEXT("a frame on time with nothing to report"), StepSeconds, Model);
		}
		RunFrame(TEXT("U-MAT-05.63"), TEXT("U-MAT-05.64"), TEXT("the dropping frame"), GetHitchSeconds(0.2f), Model);
		RunFrame(TEXT("U-MAT-05.63"), TEXT("U-MAT-05.64"), TEXT("the first frame holding debt"), StepSeconds, Model);
		RunFrame(TEXT("U-MAT-05.63"), TEXT("U-MAT-05.64"), TEXT("the second frame holding debt"), StepSeconds, Model);
		const bool bLogOff = Fixture.GetSettings().SetInt(TEXT("p.ServerCatchUp.DebugLog"), 0);
		Check(TEXT("U-MAT-05.65"), bLogOn && bLogOff, FString::Printf(TEXT("the log level was set to 2 (%d) and back to 0 (%d)"), bLogOn ? 1 : 0, bLogOff ? 1 : 0));
		for (int32 Frame = 0; Frame < 6; ++Frame)
		{
			RunFrame(TEXT("U-MAT-05.63"), TEXT("U-MAT-05.64"), TEXT("a frame on time after the log is off"), StepSeconds, Model);
		}
	});

	Case(TEXT("U-MAT-05 Catch-up stands down without a fixed step"), [this]()
	{
		const FScopedAppDeltaTime RestoreAppDeltaTime;
		if (!SetUpCatchUp(TEXT("U-MAT-05.66"), /*bFixedStep*/ false))
		{
			return;
		}
		if (!ApplySettings(TEXT("U-MAT-05.67"), FCatchUpSettings()))
		{
			return;
		}
		const float HitchSeconds = GetHitchSeconds(0.2f);
		const float Frames[] = { StepSeconds, StepSeconds, HitchSeconds, StepSeconds, StepSeconds };
		bool bIdleThroughout = true;
		FCatchUpSample Hitch;
		for (const float FrameSeconds : Frames)
		{
			const FCatchUpSample Sample = TickServerFrame(FrameSeconds);
			bIdleThroughout &= Sample.bValid && Sample.DebtSeconds == 0.0 && !Sample.bLockedDown && Sample.Scale == 1.0f;
			Hitch = (FrameSeconds == HitchSeconds) ? Sample : Hitch;
		}
		Check(TEXT("U-MAT-05.68"), Hitch.WorldDeltaSeconds == MaxFrameSeconds && bIdleThroughout,
			FString::Printf(TEXT("switched on in a world whose solver has no fixed step, a frame clamped to %.4f s left debt %.6f s, lock-down %d and scale %.4f; expected no debt, no lock-down and scale 1 on every frame"),
				Hitch.WorldDeltaSeconds, Hitch.DebtSeconds, Hitch.bLockedDown ? 1 : 0, Hitch.Scale));
	});
}

bool FNetPhysUnitMathCatchUpSpec::SetUpCatchUp(const TCHAR* Id, bool bFixedStep)
{
	using namespace UE::NetPhysics::Tests;

	FNetPhysFixtureOptions Options = MakeFixtureOptions(FNetPhysCaseContext());
	Options.PhysicsSettings.bTickPhysicsAsync = bFixedStep;
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	const UWorld* ServerWorld = Fixture.GetServerWorld();
	const AWorldSettings* WorldSettings = ServerWorld ? ServerWorld->GetWorldSettings() : nullptr;
	const UServerPhysicsCatchUpSubsystem* Subsystem = ServerWorld ? ServerWorld->GetSubsystem<UServerPhysicsCatchUpSubsystem>() : nullptr;
	if (!Check(Id, WorldSettings != nullptr && Subsystem != nullptr, TEXT("the server's world has world settings and a catch-up subsystem")))
	{
		return false;
	}
	CA_ASSUME(ServerWorld != nullptr && WorldSettings != nullptr && Subsystem != nullptr);
	StepSeconds = Fixture.GetStepSeconds();
	MinFrameSeconds = WorldSettings->MinUndilatedFrameTime;
	MaxFrameSeconds = WorldSettings->MaxUndilatedFrameTime;
	const bool bWorldIsDedicatedServer = ServerWorld->GetNetMode() == NM_DedicatedServer && (ServerWorld->WorldType == EWorldType::PIE || ServerWorld->WorldType == EWorldType::Game);
	const bool bFrameTimesUsable = WorldSettings->GetEffectiveTimeDilation() == 1.0f && MinFrameSeconds <= StepSeconds && MaxFrameSeconds >= 4.0f * StepSeconds;
	return Check(Id, bWorldIsDedicatedServer && bFrameTimesUsable && FNetPhysFixture::UsesFixedStep(ServerWorld) == bFixedStep,
		FString::Printf(TEXT("the server's world: net mode %d (dedicated server is %d), world type %d, time dilation %.3f, frame time clamps %.6f to %.6f s around a step of %.6f s, fixed step %d (asked %d)"),
			static_cast<int32>(ServerWorld->GetNetMode()), static_cast<int32>(NM_DedicatedServer), static_cast<int32>(ServerWorld->WorldType.GetValue()), WorldSettings->GetEffectiveTimeDilation(),
			MinFrameSeconds, MaxFrameSeconds, StepSeconds, FNetPhysFixture::UsesFixedStep(ServerWorld) ? 1 : 0, bFixedStep ? 1 : 0));
}

bool FNetPhysUnitMathCatchUpSpec::ApplySettings(const TCHAR* Id, const UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSettings& Settings)
{
	using namespace UE::NetPhysics::Tests;

	FScopedNetPhysicsSettings& CVars = Fixture.GetSettings();
	bool bSet = CVars.SetInt(TEXT("p.ServerCatchUp.Enabled"), Settings.bEnabled ? 1 : 0);
	bSet = CVars.SetFloat(TEXT("p.ServerCatchUp.MaxDebtMs"), Settings.MaxDebtMs) && bSet;
	bSet = CVars.SetInt(TEXT("p.ServerCatchUp.MaxExtraStepsPerFrame"), Settings.MaxExtraStepsPerFrame) && bSet;
	bSet = CVars.SetFloat(TEXT("p.ServerCatchUp.MaxDeltaTimeScale"), Settings.MaxDeltaTimeScale) && bSet;
	bSet = CVars.SetInt(TEXT("p.ServerCatchUp.CreditClientTimeDilation"), Settings.bCreditClientTimeDilation ? 1 : 0) && bSet;
	bSet = CVars.SetFloat(TEXT("np2.TimeDilationMin"), Settings.ClientDilationMin) && bSet;
	return Check(Id, bSet, FString::Printf(TEXT("the catch-up console variables could not be set: %s"), *FString::Join(CVars.GetErrors(), TEXT("; "))));
}

UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSample FNetPhysUnitMathCatchUpSpec::TickServerFrame(float FrameSeconds)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitMathCatchUp;

	FCatchUpSample Sample;
	const UWorld* ServerWorld = Fixture.GetServerWorld();
	const UServerPhysicsCatchUpSubsystem* Subsystem = ServerWorld ? ServerWorld->GetSubsystem<UServerPhysicsCatchUpSubsystem>() : nullptr;
	const FPhysScene* Scene = ServerWorld ? ServerWorld->GetPhysicsScene() : nullptr;
	if (Subsystem == nullptr || Scene == nullptr)
	{
		return Sample;
	}
	Sample.DebtBefore = Subsystem->GetDebtSeconds();
	Sample.ScaleBefore = Scene->GetNetworkDeltaTimeScale();
	const int32 SolverFrameBefore = FNetPhysFixture::GetSolverFrame(ServerWorld);

	FApp::SetDeltaTime(FrameSeconds);
	Fixture.SetFrameSeconds(FNetPhysFixture::ServerWorldIndex, FrameSeconds);
	Fixture.TickFrames(1);

	Sample.bValid = true;
	Sample.DebtSeconds = Subsystem->GetDebtSeconds();
	Sample.bLockedDown = Subsystem->IsLockedDown();
	Sample.Scale = Scene->GetNetworkDeltaTimeScale();
	Sample.Steps = FNetPhysFixture::GetSolverFrame(ServerWorld) - SolverFrameBefore;
	Sample.WorldDeltaSeconds = ServerWorld->GetDeltaSeconds();
	Sample.AppDeltaSeconds = FApp::GetDeltaTime();
	return Sample;
}

UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpModel FNetPhysUnitMathCatchUpSpec::MakeModel(const UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSettings& Settings) const
{
	UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpModel Model;
	Model.Settings = Settings;
	Model.StepSeconds = StepSeconds;
	Model.MinFrameSeconds = MinFrameSeconds;
	Model.MaxFrameSeconds = MaxFrameSeconds;
	return Model;
}

UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSample FNetPhysUnitMathCatchUpSpec::RunFrame(const TCHAR* Id, const TCHAR* StepsId, const TCHAR* What, float FrameSeconds, UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpModel& Model)
{
	using namespace UE::NetPhysics::Tests::Private::UnitMathCatchUp;

	Model.TickFrame(FrameSeconds);
	const FCatchUpSample Sample = TickServerFrame(FrameSeconds);

	/** Where the model's debt is within rounding of zero the lock-down is held only to its own rule: none without debt. */
	const bool bLockAsExpected = Model.DebtSeconds > DebtTolerance ? Sample.bLockedDown == Model.bLockedDown : (!Sample.bLockedDown || Sample.DebtSeconds > 0.0);
	Check(Id, Sample.bValid && FMath::IsNearlyEqual(Sample.DebtSeconds, Model.DebtSeconds, DebtTolerance) && bLockAsExpected && FMath::IsNearlyEqual(static_cast<double>(Sample.Scale), Model.Scale, static_cast<double>(ScaleTolerance))
		&& FMath::IsNearlyEqual(static_cast<double>(Sample.WorldDeltaSeconds), Model.ClampedSeconds, 1.0e-7),
		FString::Printf(TEXT("%s (%.6f s, ticked %.6f s): debt %.9f s, lock-down %d, scale %.6f; expected debt %.9f s, lock-down %d, scale %.6f for a tick of %.6f s"),
			What, FrameSeconds, Sample.WorldDeltaSeconds, Sample.DebtSeconds, Sample.bLockedDown ? 1 : 0, Sample.Scale, Model.DebtSeconds, Model.bLockedDown ? 1 : 0, Model.Scale, Model.ClampedSeconds));

	/** A frame of one step under a whole scale runs that many steps. */
	if (Sample.bValid && FrameSeconds == StepSeconds && FMath::RoundToFloat(Sample.ScaleBefore) == Sample.ScaleBefore)
	{
		Check(StepsId, Sample.Steps == FMath::RoundToInt32(Sample.ScaleBefore),
			FString::Printf(TEXT("%s: the solver ran %d steps in a frame of one step under scale %.6f; expected %d"), What, Sample.Steps, Sample.ScaleBefore, FMath::RoundToInt32(Sample.ScaleBefore)));
	}
	return Sample;
}

TArray<UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSample> FNetPhysUnitMathCatchUpSpec::RunHitchScenario(const TCHAR* Id, const TCHAR* StepsId, const UE::NetPhysics::Tests::Private::UnitMathCatchUp::FCatchUpSettings& Settings, float DropSeconds, int32 NumFramesAfter)
{
	using namespace UE::NetPhysics::Tests::Private::UnitMathCatchUp;

	TArray<FCatchUpSample> Samples;
	FCatchUpSettings Disabled = Settings;
	Disabled.bEnabled = false;
	if (!ApplySettings(Id, Disabled))
	{
		return Samples;
	}
	const FCatchUpSample Cleared = TickServerFrame(StepSeconds);
	if (!Check(Id, Cleared.bValid && Cleared.DebtSeconds == 0.0 && !Cleared.bLockedDown && Cleared.Scale == 1.0f,
		FString::Printf(TEXT("a frame with the switch off left debt %.6f s, lock-down %d and scale %.4f; expected a cleared subsystem to start the scenario from"), Cleared.DebtSeconds, Cleared.bLockedDown ? 1 : 0, Cleared.Scale))
		|| !ApplySettings(Id, Settings))
	{
		return Samples;
	}

	FCatchUpModel Model = MakeModel(Settings);
	RunFrame(Id, StepsId, TEXT("a frame on time before the drop"), StepSeconds, Model);
	RunFrame(Id, StepsId, TEXT("a frame on time before the drop"), StepSeconds, Model);
	Samples.Reserve(1 + NumFramesAfter);
	Samples.Add(RunFrame(Id, StepsId, TEXT("the dropping frame"), GetHitchSeconds(DropSeconds), Model));
	for (int32 Frame = 1; Frame <= NumFramesAfter; ++Frame)
	{
		Samples.Add(RunFrame(Id, StepsId, *FString::Printf(TEXT("frame %d on time after the drop"), Frame), StepSeconds, Model));
	}
	return Samples;
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
