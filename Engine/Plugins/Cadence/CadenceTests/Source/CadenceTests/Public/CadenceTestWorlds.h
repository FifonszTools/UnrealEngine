// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

#include "Containers/ArrayView.h"
#include "HAL/IConsoleManager.h"
#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"
#include "Templates/Function.h"
#include "Templates/SubclassOf.h"
#include "Tests/NetTestHelpers.h"

class UPlayerInput;
class UWorld;

/**
 * Server and client worlds under Cadence for automation specs, ticked one engine frame at a time: seeded frame times,
 * packets held back or dropped per frame, and every cvar and setting the fixture changes put back in teardown.
 */
namespace UE::Cadence::Tests
{

/** Points GWorld and the PIE instance at World for the scope, the way the engine does around a world's tick. */
struct FScopedGWorld
{
	CADENCETESTS_API explicit FScopedGWorld(UWorld* World);

private:
	UE::Net::FScopedNetTestPIERestoration Restore;
};

/**
 * Sets int and string cvars and puts every one back, newest first. A cvar that doesn't exist fails the running test. Sets at the cvar's own priority
 * (at least code priority).
 */
class FScopedCVars
{
public:
	FScopedCVars() = default;
	CADENCETESTS_API ~FScopedCVars();

	FScopedCVars(const FScopedCVars&) = delete;
	FScopedCVars& operator=(const FScopedCVars&) = delete;

	CADENCETESTS_API void SetInt(const TCHAR* Name, int32 Value);
	CADENCETESTS_API void SetString(const TCHAR* Name, const TCHAR* Value);
	CADENCETESTS_API void RestoreAll();

private:
	void Set(const TCHAR* Name, const TCHAR* Value);
	static EConsoleVariableFlags GetSetPriority(const IConsoleVariable& CVar);

	struct FSaved
	{
		FString Name;
		FString Value;
		/** The priority it had before, and the one Set used: when Set raised it, the restore removes that entry instead of setting over it. */
		EConsoleVariableFlags Priority = ECVF_SetByConstructor;
		EConsoleVariableFlags SetPriority = ECVF_SetByCode;
	};

	/** Each cvar's value before its first Set, in the order they were first set. */
	TArray<FSaved> Saved;
};

/** The cadence.* cvars the fixture applies before the worlds exist: none, Cadence Fixed Tick (cadence.FrameModel 0) or Cadence Variable Tick (cadence.FrameModel 1). */
enum class ECadenceMode : uint8 { Off, FixedTick, VariableTick };

/** Off, FixedTick or VariableTick, as written: a test path segment. */
CADENCETESTS_API const TCHAR* LexToString(ECadenceMode Mode);

/** Isolated: the mode with coalescing, ResimSpread, the frame budget and the input subscription filter off, for a spec that looks at one mechanism. AsConfigured: sets only the mode (cadence.Enable, cadence.FrameModel, cadence.CoupledPhysics, cadence.ClientPrediction) and replaces measured time with fixed values (the simulated frame delta, the ResimSpread planner's costs), every other variable stays as the project has it configured, for an end-to-end spec; the frame budget, the coalescing fit and the performance guard still read real time there. */
enum class ECadenceTestProfile : uint8 { Isolated, AsConfigured };

/** Sets Mode's cadence.* cvars as Profile has them, then what the environment passes name (CADENCE_COALESCE_PASS, CADENCE_RESIMSPREAD_PASS, CADENCE_TEST_CVARS); physics keeps its defaults and Off sets nothing. Call before the worlds exist. */
CADENCETESTS_API void ApplyCadenceCVars(FScopedCVars& CVars, ECadenceMode Mode, ECadenceTestProfile Profile = ECadenceTestProfile::Isolated);

/** Whether the client takes each server state at its own instant: the variable frame model is on (cadence.FrameModel is not 0). A spec whose counts or ceilings differ under it asks while its fixture is set up. */
CADENCETESTS_API bool IsAlignmentFromClientState();

/** Cadence replays only the input of a UCadencePlayerInput: swaps it in as the default player input class and returns the previous one. Unset when it can't be loaded. */
CADENCETESTS_API TOptional<TSubclassOf<UPlayerInput>> SwapInCadencePlayerInput();

/** Swaps in the player input class at ClassPath as the default and returns the previous one. Unset when it can't be loaded. */
CADENCETESTS_API TOptional<TSubclassOf<UPlayerInput>> SwapInPlayerInputClass(const TCHAR* ClassPath);

/**
 * Frame times for the spec ticks. Fixed is every frame 0.0166 s on both sides. The variable modes draw each frame from a seeded range like a
 * PIE session's (11 to 25 ms), so a failure reproduces: VariableShared gives the server and the client the same time each frame (one-process
 * PIE), VariableIndependent draws each side's separately (separate processes). VariableJitter is VariableShared plus network jitter: each
 * tick's packets are held back a random 50% to 100% of the lag frames, and 1% of each side's ticks lose them; with no lag frames, neither.
 * An observer client draws its frame times from a third stream under VariableIndependent and shares the client's otherwise.
 * VariableFast is VariableIndependent with the client and the observer at 2 to 5 ms frames against a 16 to 33 ms server: frames shorter than the capture spacing.
 * VariableSlow is the clients at 50 to 100 ms against that server; HitchClient and HitchServer are VariableIndependent with one 400 ms frame on that side every
 * 90 frames; ConstantSlow is the clients at 120 ms flat against that server. Under p.AsyncPhysicsBlockMode 2 the fixture waits out each world's solver after
 * its tick, so the per-frame step cap is exactly min(asked, p.MaxPhysicsStepsPerGameTick) and a run reproduces: stricter than the shipped mode, never looser.
 * ServerAtStep is the server at ServerStepSeconds flat, one physics step a frame as a game server at the physics rate runs, the clients at 11 to 25 ms inside each of its frames, their last one cut to its end.
 */
struct FFrameTimes
{
	enum class EMode : uint8 { Fixed, VariableShared, VariableIndependent, VariableJitter, VariableFast, VariableSlow, HitchClient, HitchServer, ConstantSlow, ServerAtStep };

	static constexpr float FixedSeconds = 0.0166f;
	static constexpr float MinSeconds = 0.011f;
	static constexpr float MaxSeconds = 0.025f;
	static constexpr float DropChance = 0.01f;
	static constexpr float FastMinSeconds = 0.002f;
	static constexpr float FastMaxSeconds = 0.005f;
	static constexpr float FastServerMinSeconds = 0.016f;
	static constexpr float FastServerMaxSeconds = 0.033f;
	static constexpr float SlowMinSeconds = 0.05f;
	static constexpr float SlowMaxSeconds = 0.10f;
	static constexpr float ConstantSlowSeconds = 0.12f;
	/** A spec's own constant-slow client frame time, in seconds; 0 leaves ConstantSlowSeconds. Reset it in teardown. */
	CADENCETESTS_API static float ConstantSlowOverrideSeconds;
	static float ConstantSlowFrameSeconds()
	{
		return (ConstantSlowOverrideSeconds > 0.0f) ? ConstantSlowOverrideSeconds : ConstantSlowSeconds;
	}
	static constexpr float HitchSeconds = 0.4f;
	/** A spec's own hitch frame time, in seconds; 0 leaves HitchSeconds. Reset it once the hitch frame has run. */
	CADENCETESTS_API static float HitchOverrideSeconds;
	static float HitchFrameSeconds()
	{
		return (HitchOverrideSeconds > 0.0f) ? HitchOverrideSeconds : HitchSeconds;
	}
	static constexpr int32 HitchEveryFrames = 90;
	/** ServerAtStep: the server's frame time, the physics step a spec's worlds run; the default is the testbed's. */
	float ServerStepSeconds = 1.0f / 30.0f;

	/** What one tick does with each side's outgoing packets. */
	struct FNetworkTick
	{
		uint32 ServerDelayFrames = 0;
		uint32 ClientDelayFrames = 0;
		bool bServerDrop = false;
		bool bClientDrop = false;
	};

	CADENCETESTS_API static const TCHAR* Name(EMode InMode);

	/** Restarts every sequence from its seed. */
	CADENCETESTS_API void Reset(EMode InMode);

	/** The next frame's server, client and observer times. */
	struct FFrameSet
	{
		float Server = FixedSeconds;
		float Client = FixedSeconds;
		float Observer = FixedSeconds;
	};
	CADENCETESTS_API FFrameSet NextSet();

	/** The next frame's server and client times; the observer's draw is taken too. */
	CADENCETESTS_API TPair<float, float> Next();

	/** LagFrames as is, except under VariableJitter. */
	CADENCETESTS_API FNetworkTick NextNetwork(uint32 LagFrames);

	/** True for the modes whose sides have unequal frame lengths: the fixture runs the side with shorter frames through several of them in the other side's span. */
	bool IsSpanned() const
	{
		return Mode == EMode::VariableSlow || Mode == EMode::HitchClient || Mode == EMode::HitchServer || Mode == EMode::ConstantSlow || Mode == EMode::ServerAtStep;
	}

	/** One more frame of a side inside a span, from that side's range in this mode. */
	CADENCETESTS_API float NextServerFrame();
	CADENCETESTS_API float NextClientFrame();
	CADENCETESTS_API float NextObserverFrame();

	EMode Mode = EMode::Fixed;
	FRandomStream ServerStream;
	FRandomStream ClientStream;
	FRandomStream ObserverStream;
	FRandomStream NetworkStream;
	/** Frames drawn since Reset, the hitch modes' cadence. */
	int32 FramesDrawn = 0;
};

/**
 * One frame of the server then the client, each with GWorld pointing at it and the engine frame begin/end broadcasts around them.
 * LagFrames holds back what each side sends, both ways. ClientWorld may be null.
 */
CADENCETESTS_API void TickFrame(UE::Net::FTestWorlds& TestWorld, UWorld* ServerWorld, UWorld* ClientWorld, uint32 LagFrames, float DeltaSeconds);

struct FFixtureOptions
{
	const TCHAR* MapName = TEXT("/Engine/Maps/Entry");
	const TCHAR* GameModeName = TEXT("/Script/Engine.GameMode");
	bool bConnectClient = true;
	/** A second client after the first: it drives nothing, so what the first client owns is a simulated proxy there. */
	bool bConnectObserver = false;
	/** The cadence.* cvars SetUp applies (ApplyCadenceCVars). */
	ECadenceMode CadenceMode = ECadenceMode::VariableTick;
	/** The values those cvars take; only a spec that runs AsConfigured counts as end-to-end coverage. */
	ECadenceTestProfile Profile = ECadenceTestProfile::Isolated;
	/** True: the clients' player input is Cadence's recorder (UCadencePlayerInput), as Fortnite's is. False: the plain UEnhancedPlayerInput. Set either way, so the project's default class does not decide. */
	bool bSwapPlayerInput = true;
	/** Called once the worlds exist, before the client connects. */
	TFunction<void(UE::Net::FTestWorlds&)> OnWorldsCreated;
};

/** A server, (optionally) one client and (optionally) an observer client under Cadence for one spec. SetUp in the spec or BeforeEach, TearDown in AfterEach. */
class FFixture
{
public:
	/** Applies the cvars, makes the worlds and connects the client. Returns false and fails Test (an error starting "Fixture setup") if it can't. */
	CADENCETESTS_API bool SetUp(FAutomationTestBase& Test, const FFixtureOptions& Options);

	/** Ticks once more if the worlds exist, then releases them and restores the player input class and every cvar. Safe after a failed or no SetUp. */
	CADENCETESTS_API void TearDown();

	/** Connects one client and ticks once. Returns false and fails the spec if it can't. */
	CADENCETESTS_API bool ConnectClient();

	/** Connects the observer client after the client and ticks once. Returns false and fails the spec if it can't. */
	CADENCETESTS_API bool ConnectObserver();

	/** NumTicks frames with FrameTimes (Fixed unless the spec resets it), plus VariableJitter's per-tick delay and loss when in that mode. */
	CADENCETESTS_API void Tick(int32 NumTicks = 1);

	CADENCETESTS_API bool TickUntil(TFunctionRef<bool()> Predicate, int32 MaxTicks);

	/** One frame with explicit server and client frame times, the observer's the client's; LagFrames held back both ways, no jitter or loss. */
	CADENCETESTS_API void TickTimes(float ServerSeconds, float ClientSeconds);

	/** Ticks until Cadence is active on the server and, when there is one, on the client and the observer; false after MaxTicks. */
	CADENCETESTS_API bool TickUntilEngaged(int32 MaxTicks = 300);

	/**
	 * Loses every packet of chosen server frames, with nothing left to chance: Indices count the server frames that send anything, from this
	 * call on, so {0, 1} loses the next two. Replaces any earlier request. Needs DO_ENABLE_NET_TEST; without it the spec fails.
	 */
	CADENCETESTS_API void DropServerSends(TConstArrayView<uint32> Indices);

	/** Server frames DropServerSends has lost since its last call, and whether some it asked for are still to come. */
	uint32 GetServerSendsDropped() const { return ServerSendsDropped; }
	bool HasServerSendsToDrop() const { return !ServerSendsToDrop.IsEmpty(); }

	FScopedCVars CVars;
	TSharedPtr<UE::Net::FTestWorlds> TestWorld;
	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;
	UE::Net::FTestWorldInstance::FContext ObserverContext;
	uint32 ClientId = 0;
	/** INDEX_NONE without an observer. */
	int32 ObserverId = INDEX_NONE;
	/** Frames each side holds back the packets it sends, in both directions. 0 = none. */
	uint32 LagFrames = 0;
	/** Chance that a tick's packets from the server are all lost, drawn from ServerDropStream in every frame-time mode. 0 = none. */
	float ServerDropChance = 0.0f;
	FRandomStream ServerDropStream{0x5EED};
	FFrameTimes FrameTimes;
	/** The frame times of the most recent tick. */
	FFrameTimes::FFrameSet LastFrameSet;
	/** Called before every fast client frame under VariableFast, and before every client frame beyond the tick's first in the spanned modes while the server's frame is the longer: where a spec re-injects the input it gave the tick's first frame, which the other modes hold through the tick. */
	TFunction<void()> BeforeFastClientFrame;

private:
	void Fail(const TCHAR* What);
	void TickOnce(float ServerSeconds, float ClientSeconds, float ObserverSeconds, const FFrameTimes::FNetworkTick& Network);
	/** The server's frame under its own GWorld, with the frame's drop or delay. */
	void TickServerWorld(float Seconds, const FFrameTimes::FNetworkTick& Network);
	/** One client's frame under its own GWorld, with its own time and the frame's drop or delay; Context follows the client when the frame took it to another world. */
	void TickClientWorld(UE::Net::FTestWorldInstance::FContext& Context, int32 Id, float Seconds, const FFrameTimes::FNetworkTick& Network);
	uint64 CountServerPacketsSent() const;

	TArray<uint32> ServerSendsToDrop;
	uint32 ServerSendIndex = 0;
	uint32 ServerSendsDropped = 0;

	FAutomationTestBase* Test = nullptr;
	TOptional<TSubclassOf<UPlayerInput>> SavedPlayerInputClass;
};

/**
 * A spec on FFixture that runs its world tests under Cadence Fixed Tick and Variable Tick: Define() hands them to DefineForEachCadenceMode, and each
 * test sets the fixture up itself with FixtureOptions(), which carries the mode of the Describe it runs under. FWorldsSpecBase sets the worlds up before
 * each test instead. Declare one with BEGIN_DEFINE_CADENCE_SPEC.
 */
class FSpecBase : public FAutomationSpecBase
{
public:
	CADENCETESTS_API explicit FSpecBase(const FString& InName);

	/** One Describe per mode, FixedTick then VariableTick, each running InnerTests with CadenceMode set to it. Tests that build no world belong outside it, run once. */
	CADENCETESTS_API void DefineForEachCadenceMode(TFunction<void()> InnerTests);

	/** One Describe named after Mode, running InnerTests with CadenceMode set to it: Off for a control test, say. */
	CADENCETESTS_API void DefineForCadenceMode(ECadenceMode Mode, TFunction<void()> InnerTests);

	/** Default options with the current mode. */
	CADENCETESTS_API FFixtureOptions FixtureOptions() const;

	FFixture Fixture;
	ECadenceMode CadenceMode = ECadenceMode::VariableTick;

protected:
	/** Runs before each test of a mode Describe, once CadenceMode is set. Nothing here: the tests set the fixture up themselves. */
	virtual void BeforeEachModeTest()
	{
	}

private:
	void DefineForCadenceModes(TConstArrayView<ECadenceMode> Modes, TFunction<void()> InnerTests);
};

/**
 * A spec whose every mode test starts on the fixture's worlds: BeforeEachModeTest calls SetUpWorlds, and an error it adds skips the test body while
 * AfterEach still runs. Override SetUpWorlds to add what the suite needs on top of the default worlds.
 */
class FWorldsSpecBase : public FSpecBase
{
public:
	CADENCETESTS_API explicit FWorldsSpecBase(const FString& InName);

protected:
	/** The default worlds: Fixture.SetUp with FixtureOptions(). False, the error already added, when they could not be made. */
	CADENCETESTS_API virtual bool SetUpWorlds();

	CADENCETESTS_API virtual void BeforeEachModeTest() override;
};

} // namespace UE::Cadence::Tests

/** A spec derived from TBaseClass, UE::Cadence::Tests::FSpecBase or FWorldsSpecBase, as BEGIN_DEFINE_SPEC derives one from FAutomationSpecBase. Close with END_DEFINE_CADENCE_SPEC. */
#define BEGIN_DEFINE_CADENCE_SPEC(TClass, TBaseClass, PrettyName, TFlags) \
	class TClass : public TBaseClass \
	{ \
	public: \
		TClass(const FString& InName) \
			: TBaseClass(InName) \
		{ \
			static_assert(!!((TFlags) & EAutomationTestFlags_ApplicationContextMask), "AutomationTest has no application flag. It shouldn't run. See AutomationTest.h."); \
		} \
		virtual EAutomationTestFlags GetTestFlags() const override { return (TFlags); } \
		using TBaseClass::GetTestSourceFileName; \
		virtual FString GetTestSourceFileName() const override { return TEXT(__FILE__); } \
		using TBaseClass::GetTestSourceFileLine; \
		virtual int32 GetTestSourceFileLine() const override { return __LINE__; } \
	protected: \
		virtual FString GetBeautifiedTestName() const override { return PrettyName; } \
		virtual void Define() override;

#define END_DEFINE_CADENCE_SPEC(TClass) \
	}; \
	namespace \
	{ \
		TClass TClass##AutomationSpecInstance(TEXT(#TClass)); \
	}

/**
 * Fails the running test with What and returns from the enclosing void function when Expression is null.
 * ENTITY_TEST_NOT_NULL does the same for the suites on EntityTestSuite.
 * A statement of its own right after the lookup: the static analyzer follows its early return.
 * It does not for a pointer checked inside a test call's argument.
 */
#define CADENCE_TEST_NOT_NULL(What, Expression) \
	if (!((Expression) != nullptr)) \
	{ \
		FAutomationTestFramework::Get().GetCurrentTest()->AddError(What TEXT(": " #Expression " != nullptr")); \
		return; \
	}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
