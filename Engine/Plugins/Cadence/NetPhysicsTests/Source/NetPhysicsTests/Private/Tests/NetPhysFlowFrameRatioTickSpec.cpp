// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Misc/AutomationTest.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysTestFrames.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Flow.FrameRatio, the clock: what the tick offset handshake and the time dilation do over time for a client that steps slower than the server. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioTickSpec, "Flow.FrameRatio", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** FRT-03 for one ratio. bFrameAtServerRate: the clients tick at the server's frame time and step on every Ratio-th tick; else they tick once per step. */
	void RunSteady(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio, int32 TicksPerServerFrame);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysFlowFrameRatioTickSpec)

void FNetPhysFlowFrameRatioTickSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-03a Steady 30 s at ratio 2, one step per client frame"), [this, Context]()
		{
			RunSteady(Context, TEXT("FRT-03a"), 2, /*TicksPerServerFrame*/ 0);
		});

		Case(TEXT("FRT-03b Steady 30 s at ratio 4, one step per client frame"), [this, Context]()
		{
			RunSteady(Context, TEXT("FRT-03b"), 4, /*TicksPerServerFrame*/ 0);
		});

		Case(TEXT("FRT-03c Steady 30 s at ratio 2, a step every second client frame"), [this, Context]()
		{
			RunSteady(Context, TEXT("FRT-03c"), 2, /*TicksPerServerFrame*/ 1);
		});

		Case(TEXT("FRT-03d Steady 30 s at ratio 4, a step every fourth client frame"), [this, Context]()
		{
			RunSteady(Context, TEXT("FRT-03d"), 4, /*TicksPerServerFrame*/ 1);
		});

		Case(TEXT("FRT-04c Steady 30 s at ratio 2, the client at 60 frames a second: a step every fourth client frame"), [this, Context]()
		{
			RunSteady(Context, TEXT("FRT-04c"), 2, /*TicksPerServerFrame*/ 2);
		});
	});
}

void FNetPhysFlowFrameRatioTickSpec::RunSteady(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, int32 Ratio, int32 TicksPerServerFrame)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::FrameRatioRows;

	if (!FrameRatioRows::SetUp(*this, MakeFixtureOptions(Context), Ratio, Ratio))
	{
		return;
	}
	const bool bFrameAtServerRate = TicksPerServerFrame > 0;
	if (bFrameAtServerRate)
	{
		/** A client that draws at the server's rate or a multiple of it and steps its physics at a divisor of it: its frames come a server step or a part of one apart, and its packets are held as long as the fixture's. */
		for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
		{
			const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
			Fixture.SetFrameSeconds(WorldIndex, Fixture.GetStepSeconds() / static_cast<float>(TicksPerServerFrame));
			Fixture.SetTickCadence(WorldIndex, TicksPerServerFrame, 1);
			Fixture.SetLagFrames(WorldIndex, Fixture.GetLagFrames() * static_cast<uint32>(TicksPerServerFrame));
		}
	}
	if (!Fixture.TickUntilSynced())
	{
		return;
	}
	const int32 SyncedFrame = Fixture.GetEngineFrame();
	const int32 SettleFrames = 30;
	const int32 NumFrames = 900;
	Fixture.TickFrames(SettleFrames + NumFrames);
	const int32 FromFrame = SyncedFrame + SettleFrames;
	const int32 ToFrame = Fixture.GetEngineFrame();

	const FNetPhysFrameReader& Frames = Fixture.GetFrames();
	const int32 ClientLagFrames = bFrameAtServerRate ? static_cast<int32>(Fixture.GetLagFrames()) : GetClientLagTicks(Fixture, Ratio) * Ratio;
	const int32 ExpectedMinLead = ClientLagFrames + 1 + GetBufferFrames(Fixture);
	for (int32 ClientIndex = 0; ClientIndex < Fixture.NumClients(); ++ClientIndex)
	{
		const int32 WorldIndex = FNetPhysFixture::GetClientWorldIndex(ClientIndex);
		int32 NumOffsetChanges = 0;
		int32 NumScaleChanges = 0;
		int32 MinLead = MAX_int32;
		int32 MaxLead = MIN_int32;
		float MinScale = TNumericLimits<float>::Max();
		float MaxScale = TNumericLimits<float>::Lowest();
		double ScaleSum = 0.0;
		int32 NumRows = 0;
		int32 FirstSolverFrame = 0;
		int32 LastSolverFrame = 0;
		for (int32 EngineFrame = SyncedFrame + 1; EngineFrame <= ToFrame; ++EngineFrame)
		{
			const int32 Row = Frames.FindGameThreadRow(WorldIndex, EngineFrame);
			const int32 ServerRow = Frames.FindGameThreadRow(ServerWorld, EngineFrame);
			if (Row < 1 || ServerRow == INDEX_NONE)
			{
				continue;
			}
			const FNetPhysGameThreadFrame Frame = Frames.GetGameThreadFrame(WorldIndex, Row);
			const FNetPhysGameThreadFrame Previous = Frames.GetGameThreadFrame(WorldIndex, Row - 1);
			NumOffsetChanges += (Frame.TickOffset != Previous.TickOffset || !Frame.bTickOffsetAssigned) ? 1 : 0;
			if (EngineFrame < FromFrame)
			{
				continue;
			}
			FirstSolverFrame = NumRows == 0 ? Frame.SolverFrame : FirstSolverFrame;
			LastSolverFrame = Frame.SolverFrame;
			++NumRows;
			NumScaleChanges += Frame.DeltaTimeScale != Previous.DeltaTimeScale ? 1 : 0;
			const int32 Lead = Frame.SolverFrame * Ratio + Frame.TickOffset - Frames.GetGameThreadFrame(ServerWorld, ServerRow).SolverFrame;
			MinLead = FMath::Min(MinLead, Lead);
			MaxLead = FMath::Max(MaxLead, Lead);
			MinScale = FMath::Min(MinScale, Frame.DeltaTimeScale);
			MaxScale = FMath::Max(MaxScale, Frame.DeltaTimeScale);
			ScaleSum += static_cast<double>(Frame.DeltaTimeScale);
			RecorderHash.Add(Lead);
			RecorderHash.Add(static_cast<double>(Frame.DeltaTimeScale));
		}
		const double MeanScale = NumRows > 0 ? ScaleSum / static_cast<double>(NumRows) : 0.0;
		const int32 NumSteps = LastSolverFrame - FirstSolverFrame;
		const TCHAR* ClientName = ClientIndex == OwnerClient ? TEXT("Owner") : TEXT("Observer");
		LogValue(*FString::Printf(TEXT("%sOffsetChanges"), ClientName), NumOffsetChanges);
		LogValue(*FString::Printf(TEXT("%sScaleMin"), ClientName), MinScale);
		LogValue(*FString::Printf(TEXT("%sScaleMax"), ClientName), MaxScale);
		LogValue(*FString::Printf(TEXT("%sScaleMean"), ClientName), MeanScale);
		LogValue(*FString::Printf(TEXT("%sScaleChanges"), ClientName), NumScaleChanges);
		LogValue(*FString::Printf(TEXT("%sLeadMin"), ClientName), MinLead);
		LogValue(*FString::Printf(TEXT("%sLeadMax"), ClientName), MaxLead);
		LogValue(*FString::Printf(TEXT("%sSteps"), ClientName), NumSteps);

		Check(*FString::Printf(TEXT("%s.1"), Id), NumOffsetChanges == 0, FString::Printf(TEXT("client %d: the tick offset changed %d times in %d frames of steady running, expected never"), ClientIndex, NumOffsetChanges, ToFrame - SyncedFrame));
		Check(*FString::Printf(TEXT("%s.2"), Id), MinScale == 1.0f && MaxScale == 1.0f, FString::Printf(TEXT("client %d: the delta time scale ran from %.5f to %.5f (mean %.5f, %d changes) over the last %d frames, expected 1 throughout"), ClientIndex, MinScale, MaxScale, MeanScale, NumScaleChanges, NumFrames));
		/** A client that asks between two of its steps names a step it takes up to Ratio - 1 frames later, so its lead is that much lower for good; it still spans the server frames of one step and no more. */
		const int32 LowestMinLead = bFrameAtServerRate ? ExpectedMinLead - (Ratio - 1) : ExpectedMinLead;
		Check(*FString::Printf(TEXT("%s.3"), Id), MinLead >= LowestMinLead && MinLead <= ExpectedMinLead && MaxLead - MinLead == Ratio - 1,
			FString::Printf(TEXT("client %d: the lead ran from %d to %d server frames over the last %d frames, expected from %d (at the least %d) to %d more: the lag, one frame and the buffer, and the server frames of one step of the client"), ClientIndex, MinLead, MaxLead, NumFrames, ExpectedMinLead, LowestMinLead, Ratio - 1));
		/** A client level with the server takes one step per Ratio server frames, give or take the one that is under way. */
		Check(*FString::Printf(TEXT("%s.4"), Id), FMath::Abs(NumSteps * Ratio - (NumRows - 1)) <= Ratio, FString::Printf(TEXT("client %d: %d steps of %d server frames in %d engine frames, expected one step per %d frames"), ClientIndex, NumSteps, Ratio, NumRows - 1, Ratio));
		RecorderHash.Add(NumOffsetChanges);
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
