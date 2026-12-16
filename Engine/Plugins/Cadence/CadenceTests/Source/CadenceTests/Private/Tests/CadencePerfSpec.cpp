// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// Cadence.Perf: headless CPU and memory ladders over the state cache, the game-thread resim and the input, logged as CADENCEPERF records for run_perf.sh and compare_perf.py.

#include "CadenceMemoryTracker.h"
#include "CadencePerfCounters.h"
#include "CadencePerfMeter.h"
#include "CadencePerfSources.h"
#include "CadenceTestPawn.h"
#include "CadenceTestWorlds.h"

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "EnhancedInputSubsystems.h"
#include "GameFramework/PlayerController.h"
#include "HAL/LowLevelMemTracker.h"
#include "HAL/PlatformMisc.h"
#include "InputActionValue.h"
#include "Misc/AutomationTest.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** CPU per phase and bytes per structure under synthetic load, one CADENCEPERF line each; nothing is judged here, compare_perf.py judges two runs against each other. */
BEGIN_DEFINE_SPEC(FCadencePerfSpec, "Cadence.Perf", EAutomationTestFlags::EditorContext | EAutomationTestFlags::PerfFilter)
	UE::Cadence::Tests::FFixture Fixture;
	UE::Cadence::Tests::FPerfSourceSet Sources;
	UE::Cadence::Tests::FPerfInputFeeder Feeder;
	UE::Cadence::Tests::Perf::FMeter Meter;
	UE::Cadence::Tests::Perf::FBudget Budget;
	FString Prefix;
	/** The server's replicated state stamp after each tick, newest last, so a feed can name the stamp of D ticks ago. */
	TArray<int64> ServerStamps;
	UEnhancedInputLocalPlayerSubsystem* ClientInput = nullptr;
	FVector2D Stick = FVector2D::ZeroVector;

	/** Worlds under Mode, Cadence engaged on every side; with a test pawn possessed and enrolled on both sides when asked. False with an error when it cannot. */
	bool SetUpWorlds(const UE::Cadence::Tests::Perf::FRunMode& Mode, bool bObserver, bool bTestPawn);
	void BeginScenario(const TCHAR* Spec, const TCHAR* Scenario, const UE::Cadence::Tests::Perf::FRunMode& Mode, const FString& Axis);
	const UCadenceSubsystem* CadenceOf(const UE::Net::FTestWorldInstance::FContext& Context) const;
	/** One fixture tick: PreTick before it, the server stamp recorded after it, PostTick after that, then the sample when measuring. */
	void TickOnce(TFunctionRef<void()> PreTick, TFunctionRef<void()> PostTick, bool bMeasure);
	/** The warm-up, then the measured windows, then the CPU and memory records. */
	void RunWindows(TFunctionRef<void(int32 TickIndex)> PreTick, TFunctionRef<void(int32 TickIndex)> PostTick);
	int64 StampAgo(int32 Ticks) const;
END_DEFINE_SPEC(FCadencePerfSpec)

bool FCadencePerfSpec::SetUpWorlds(const UE::Cadence::Tests::Perf::FRunMode& Mode, bool bObserver, bool bTestPawn)
{
	using namespace UE::Cadence::Tests;
	ServerStamps.Reset();
	Stick = FVector2D::ZeroVector;
	ClientInput = nullptr;
	Fixture.LagFrames = 3;
	Fixture.FrameTimes.Reset(Mode.FrameMode);

	FFixtureOptions Options;
	Options.CadenceMode = Mode.CadenceMode;
	Options.bConnectObserver = bObserver;
	if (bTestPawn)
	{
		FCadenceTestPawnParams Params;
		Params.bPushOpaque = true;
		ACadenceTestPawn::NextParams = Params;
		Options.GameModeName = TEXT("/Script/CadenceTests.CadenceTestGameMode");
	}
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	if (!Fixture.TickUntilEngaged(300))
	{
		AddError(TEXT("Cadence did not engage on every side within 300 ticks"));
		return false;
	}
	if (bTestPawn)
	{
		TWeakObjectPtr<ACadenceTestPawn> ServerPawn;
		TWeakObjectPtr<ACadenceTestPawn> ClientPawn;
		const bool bPawns = Fixture.TickUntil([this, &ServerPawn, &ClientPawn]()
		{
			const APlayerController* ServerPC = Fixture.TestWorld->GetServerPlayerControllerOfClient(Fixture.ClientId);
			ACadenceTestPawn* Server = ServerPC ? Cast<ACadenceTestPawn>(ServerPC->GetPawn()) : nullptr;
			ACadenceTestPawn* Client = Server ? Fixture.TestWorld->FindReplicatedObjectOnClient(Server, Fixture.ClientId) : nullptr;
			ServerPawn = Server;
			ClientPawn = Client;
			return Server != nullptr && Client != nullptr && Server->IsEnrolled() && Client->IsEnrolled();
		}, 300);
		if (!bPawns)
		{
			AddError(TEXT("No enrolled test pawn on both sides within 300 ticks"));
			return false;
		}
		ClientInput = ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(Fixture.ClientContext.World->GetFirstLocalPlayerFromController());
		if (ClientInput == nullptr)
		{
			AddError(TEXT("The client has no Enhanced Input local player subsystem"));
			return false;
		}
	}
	return true;
}

void FCadencePerfSpec::BeginScenario(const TCHAR* Spec, const TCHAR* Scenario, const UE::Cadence::Tests::Perf::FRunMode& Mode, const FString& Axis)
{
	Budget = UE::Cadence::Tests::Perf::FBudget::Get();
	Meter = UE::Cadence::Tests::Perf::FMeter();
	Prefix = FString::Printf(TEXT("spec=%s|scenario=%s|mode=%s|axis=%s"), Spec, Scenario, Mode.Name, *Axis);
}

const UCadenceSubsystem* FCadencePerfSpec::CadenceOf(const UE::Net::FTestWorldInstance::FContext& Context) const
{
	return UCadenceSubsystem::GetActiveFor(Context.World);
}

void FCadencePerfSpec::TickOnce(TFunctionRef<void()> PreTick, TFunctionRef<void()> PostTick, bool bMeasure)
{
	PreTick();
	Fixture.Tick(1);
	if (const UCadenceSubsystem* ServerCadence = CadenceOf(Fixture.ServerContext))
	{
		ServerStamps.Add(ServerCadence->GetReplicatedStateFrame(nullptr));
		if (ServerStamps.Num() > 1024)
		{
			ServerStamps.RemoveAt(0, ServerStamps.Num() - 1024, EAllowShrinking::No);
		}
	}
	PostTick();
	if (bMeasure)
	{
		TArray<const UCadenceSubsystem*> Cadences;
		UE::Cadence::Tests::Perf::GatherCadences(Fixture, Cadences);
		Meter.Sample(Cadences);
	}
}

void FCadencePerfSpec::RunWindows(TFunctionRef<void(int32 TickIndex)> PreTick, TFunctionRef<void(int32 TickIndex)> PostTick)
{
	int32 TickIndex = 0;
	for (int32 Index = 0; Index < Budget.Warmup; ++Index, ++TickIndex)
	{
		TickOnce([&]() { PreTick(TickIndex); }, [&]() { PostTick(TickIndex); }, false);
	}
	TArray<const UCadenceSubsystem*> Cadences;
	for (int32 Repeat = 0; Repeat < Budget.Repeats; ++Repeat)
	{
		UE::Cadence::Tests::Perf::GatherCadences(Fixture, Cadences);
		Meter.BeginWindow(Cadences);
		for (int32 Index = 0; Index < Budget.Frames; ++Index, ++TickIndex)
		{
			TickOnce([&]() { PreTick(TickIndex); }, [&]() { PostTick(TickIndex); }, true);
		}
		UE::Cadence::Tests::Perf::GatherCadences(Fixture, Cadences);
		Meter.EndWindow(Cadences);
	}
	Meter.Report(*this, Prefix);
	UE::Cadence::Tests::Perf::GatherCadences(Fixture, Cadences);
	UE::Cadence::Tests::Perf::ReportMemory(*this, Prefix, Cadences);
}

int64 FCadencePerfSpec::StampAgo(int32 Ticks) const
{
	const int32 Index = ServerStamps.Num() - 1 - Ticks;
	return ServerStamps.IsValidIndex(Index) ? ServerStamps[Index] : 0;
}

void FCadencePerfSpec::Define()
{
	using namespace UE::Cadence::Tests;
	using namespace UE::Cadence::Tests::Perf;

	AfterEach([this]()
	{
		Sources.Destroy();
		Feeder.Destroy();
		ClientInput = nullptr;
		Fixture.TearDown();
	});

	for (const FRunMode& Mode : RunModes())
	{
		Describe(Mode.Name, [this, &Mode]()
		{
			Describe("StateCache", [this, &Mode]()
			{
				for (const int32 NumSources : { 1, 10, 100, 1000 })
				{
					for (const bool bMoving : { false, true })
					{
						const TCHAR* Scenario = bMoving ? TEXT("Moving") : TEXT("Idle");
						It(*FString::Printf(TEXT("%s sources, N=%d: a matching server state for every source every tick"), Scenario, NumSources), [this, &Mode, NumSources, bMoving, Scenario]()
						{
							BeginScenario(TEXT("StateCache"), Scenario, Mode, FString::Printf(TEXT("N:%d"), NumSources));
							if (!SetUpWorlds(Mode, /*bObserver*/ false, /*bTestPawn*/ false))
							{
								return;
							}
							/** The compare path alone: a matching state must not replay under the variable frame's resim-always rule. */
							Fixture.CVars.SetInt(TEXT("cadence.VariableFrame.ResimAlways"), 0);
							if (!Sources.Create(Fixture.ClientContext.World, NumSources, bMoving ? 30.0 : 0.0))
							{
								AddError(TEXT("Could not create the tracked sources on the client"));
								return;
							}
							const int32 Lag = static_cast<int32>(Fixture.LagFrames);
							RunWindows([](int32) {}, [this, Lag](int32) { Sources.FeedServerState(StampAgo(Lag), 0.0); });
						});
					}
				}
			});

			Describe("Resim", [this, &Mode]()
			{
				for (const int32 Depth : { 8, 16, 32, 64, 128 })
				{
					for (const int32 NumSources : { 1, 10, 100 })
					{
						It(*FString::Printf(TEXT("depth %d ticks, N=%d: a diverged server state for every source every 8 ticks"), Depth, NumSources), [this, &Mode, Depth, NumSources]()
						{
							BeginScenario(TEXT("Resim"), TEXT("Diverged"), Mode, FString::Printf(TEXT("D:%d,N:%d"), Depth, NumSources));
							if (!SetUpWorlds(Mode, /*bObserver*/ false, /*bTestPawn*/ false))
							{
								return;
							}
							if (!Sources.Create(Fixture.ClientContext.World, NumSources, 30.0))
							{
								AddError(TEXT("Could not create the tracked sources on the client"));
								return;
							}
							/** A rung past the history depth asks for replays the rings cannot hold: the cache's age-out warnings are its answer, not a failure of the spec. */
							const UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
							if (ClientCadence != nullptr && Depth >= ClientCadence->GetHistoryBudget().StepRecords)
							{
								AddExpectedMessage(TEXT("the oldest the state rings can restore"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1, false);
							}
							RunWindows([](int32) {}, [this, Depth](int32 TickIndex)
							{
								if (TickIndex % 8 == 0)
								{
									Sources.FeedServerState(StampAgo(Depth), 10.0);
								}
							});
						});
					}
				}
			});

			Describe("ResimCoalesced", [this, &Mode]()
			{
				for (const int32 Depth : { 16, 32 })
				{
					for (const int32 NumSources : { 10, 100 })
					{
						It(*FString::Printf(TEXT("depth %d ticks, N=%d: the Resim ladder with every resim forced to coalesce"), Depth, NumSources), [this, &Mode, Depth, NumSources]()
						{
							BeginScenario(TEXT("Resim"), TEXT("DivergedCoalesced"), Mode, FString::Printf(TEXT("D:%d,N:%d"), Depth, NumSources));
							if (!SetUpWorlds(Mode, /*bObserver*/ false, /*bTestPawn*/ false))
							{
								return;
							}
							/** A budget no resim meets: every resim past the accurate head coalesces at the largest group, which is what the ladder measures. */
							Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), 1);
							Fixture.CVars.SetString(TEXT("cadence.Resim.Coalescing.BudgetMultiplier"), TEXT("0.000001"));
							/** The fast client ages out resims 32 ticks deep: the cache's age-out warning is the ladder's answer, not a failure of the spec. */
							AddExpectedMessage(TEXT("the oldest the state rings can restore"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1, false);
							if (!Sources.Create(Fixture.ClientContext.World, NumSources, 30.0))
							{
								AddError(TEXT("Could not create the tracked sources on the client"));
								return;
							}
							RunWindows([](int32) {}, [this, Depth](int32 TickIndex)
							{
								if (TickIndex % 8 == 0)
								{
									Sources.FeedServerState(StampAgo(Depth), 10.0);
								}
							});
						});
					}
				}
			});

			if (Mode.CadenceMode == ECadenceMode::VariableTick)
			{
				Describe("ResimSpread", [this, &Mode]()
				{
					/** The same costly resim served five ways: in one frame, folded to fit one frame, and in slices at two slice sizes and under a frame clamp. */
					struct FVariant
					{
						const TCHAR* Name;
						int32 ResimSpread;
						int32 Coalescing;
						const TCHAR* SliceFrameFraction;
						int32 MaxFrames;
					};
					static const FVariant Variants[] =
					{
						{ TEXT("OneFrame"), 0, 0, TEXT("0.5"), 0 },
						{ TEXT("Coalesced"), 0, 1, TEXT("0.5"), 0 },
						{ TEXT("ResimSpread"), 1, 1, TEXT("0.5"), 0 },
						{ TEXT("ResimSpreadFullFrame"), 1, 1, TEXT("1.0"), 0 },
						{ TEXT("ResimSpreadMaxFrames3"), 1, 1, TEXT("0.5"), 3 },
					};
					/** The deepest state each client's history still resimulates: the fast client ages out most of those 32 ticks deep, and its rungs would compare corrections at the head, not resims. */
					const int32 Depth = (Mode.FrameMode == FFrameTimes::EMode::VariableFast) ? 16 : 32;
					for (const FVariant& Variant : Variants)
					{
						for (const int32 StepMicroseconds : { 250, 1000 })
						{
							It(*FString::Printf(TEXT("%s, a step of %d us: depth %d ticks, N=10, a diverged server state every 8 ticks"), Variant.Name, StepMicroseconds, Depth), [this, Mode, Variant, StepMicroseconds, Depth]()
							{
								BeginScenario(TEXT("ResimSpread"), Variant.Name, Mode, FString::Printf(TEXT("D:%d,N:10,StepUs:%d"), Depth, StepMicroseconds));
								if (!SetUpWorlds(Mode, /*bObserver*/ false, /*bTestPawn*/ false))
								{
									return;
								}
								/** The shipped budgets, which the fixture's worlds turn off, and a step that costs real time: a resim from a fraction of the 33 ms frame budget to several of them. */
								Fixture.CVars.SetInt(TEXT("cadence.Resim.Coalescing.Enable"), Variant.Coalescing);
								Fixture.CVars.SetString(TEXT("cadence.Perf.FrameBudgetMs"), TEXT("33"));
								Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.Enable"), Variant.ResimSpread);
								Fixture.CVars.SetString(TEXT("cadence.Resim.ResimSpread.SliceFrameFraction"), Variant.SliceFrameFraction);
								Fixture.CVars.SetInt(TEXT("cadence.Resim.ResimSpread.MaxFrames"), Variant.MaxFrames);
								Fixture.CVars.SetInt(TEXT("cadence.Debug.ResimBurnUs"), StepMicroseconds);
								if (!Sources.Create(Fixture.ClientContext.World, 10, 30.0))
								{
									AddError(TEXT("Could not create the tracked sources on the client"));
									return;
								}
								/** A rung past the history depth asks for replays the rings cannot hold: the cache's age-out warnings are its answer, not a failure of the spec. */
								const UCadenceSubsystem* ClientCadence = Fixture.ClientContext.World->GetSubsystem<UCadenceSubsystem>();
								if (ClientCadence != nullptr && Depth >= ClientCadence->GetHistoryBudget().StepRecords)
								{
									AddExpectedMessage(TEXT("the oldest the state rings can restore"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1, false);
								}
								RunWindows([](int32) {}, [this, Depth](int32 TickIndex)
								{
									if (TickIndex % 8 == 0)
									{
										Sources.FeedServerState(StampAgo(Depth), 10.0);
									}
								});
							});
						}
					}
				});
			}

			Describe("Input", [this, &Mode]()
			{
				for (const int32 Lag : { 0, 4, 12 })
				{
					It(*FString::Printf(TEXT("one player's stick pulses through the server to an observer at lag %d"), Lag), [this, &Mode, Lag]()
					{
						BeginScenario(TEXT("Input"), TEXT("Pulses"), Mode, FString::Printf(TEXT("Lag:%d"), Lag));
						if (!SetUpWorlds(Mode, /*bObserver*/ true, /*bTestPawn*/ true))
						{
							return;
						}
						Fixture.LagFrames = static_cast<uint32>(Lag);
						/** A lag rung whose round trip nears the history depth can age a correction out of the fixed tick's step records: the cache's warning is the ladder's answer, not a failure. */
						AddExpectedMessage(TEXT("the oldest the state rings can restore"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1, false);
						AddExpectedMessage(TEXT("the oldest capture held"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1, false);
						RunWindows([this](int32 TickIndex)
						{
							/** Held 20 frames, released 10: every press and release edge plus a held level. */
							Stick = (TickIndex % 30 < 20) ? FVector2D(1.0, 0.0) : FVector2D::ZeroVector;
							if (ClientInput != nullptr && !Stick.IsNearlyZero())
							{
								ClientInput->InjectInputForAction(ACadenceTestPawn::GetMoveAction(), FInputActionValue(Stick), TArray<UInputModifier*>(), TArray<UInputTrigger*>());
							}
						}, [](int32) {});
					});
				}

				for (const int32 NumPlayers : { 1, 16, 64 })
				{
					for (const int32 NumActions : { 1, 4 })
					{
						It(*FString::Printf(TEXT("the server ingests %d synthetic players with %d actions every frame"), NumPlayers, NumActions), [this, &Mode, NumPlayers, NumActions]()
						{
							BeginScenario(TEXT("Input"), TEXT("ServerIngest"), Mode, FString::Printf(TEXT("P:%d,A:%d"), NumPlayers, NumActions));
							if (!SetUpWorlds(Mode, /*bObserver*/ false, /*bTestPawn*/ false))
							{
								return;
							}
							if (!Feeder.Create(Fixture.ServerContext.World, NumPlayers, NumActions))
							{
								AddError(TEXT("Could not create the synthetic input feeder on the server"));
								return;
							}
							/** Ingested after the tick, inside the frame the sample reads, for the server's next frame to apply. */
							RunWindows([](int32) {}, [this](int32) { Feeder.IngestFrame(); });
						});
					}
				}
			});
		});
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
