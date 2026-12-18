// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "PhysicsEngine/PhysicsSettings.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::KitSpec
{
	static int32 GetIntCVar(const TCHAR* Name)
	{
		const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name, /*bTrackFrequentCalls*/ false);
		return CVar ? CVar->GetInt() : INDEX_NONE;
	}

	static float GetFloatCVar(const TCHAR* Name)
	{
		const IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name, /*bTrackFrequentCalls*/ false);
		return CVar ? CVar->GetFloat() : 0.0f;
	}
}

/** The kit itself: the pending selection, the settings scope, checks and controls, the recorder hash and the fixture's own tick. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysKitSpec, "Kit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** A body with one check that holds and one that holds only while bMechanismOn. */
	void RunCheckPair(bool bMechanismOn);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysKitSpec)

void FNetPhysKitSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::KitSpec;

	Describe("Pending", [this]()
	{
		It("routes a case nobody listed to the gating root", [this]()
		{
			const FNetPhysRouting Routing = SelectRoot(TEXTVIEW("RSM-02"), FName("Actor"), FName("Stock"), ENetPhysHostCapability::Body, ENetPhysHostCapability::Body, TConstArrayView<FNetPhysPendingEntry>());
			TestTrue(TEXT("root is the gating root"), Routing.Root == ENetPhysRoot::Main);
			TestNull(TEXT("no entry"), Routing.Entry);
		});

		It("routes a listed case to the pending root on the host and driver the entry names", [this]()
		{
			const FNetPhysPendingEntry List[] = {
				{ TEXT("RSM-02"), FName("Entity"), NAME_None, ENetPhysPendingKind::EntityGap, ENetPhysPendingSide::SGPhysics, TEXT("reason one") },
				{ TEXT("TCK-01"), NAME_None, FName("CadenceFixed"), ENetPhysPendingKind::KnownGap, ENetPhysPendingSide::Cadence, TEXT("reason two") },
			};
			const ENetPhysHostCapability None = ENetPhysHostCapability::None;

			const FNetPhysRouting OnEntity = SelectRoot(TEXTVIEW("RSM-02"), FName("Entity"), FName("Stock"), None, None, List);
			TestTrue(TEXT("RSM-02 on Entity is pending"), OnEntity.Root == ENetPhysRoot::Pending);
			TestTrue(TEXT("RSM-02 on Entity names its entry"), OnEntity.Entry == &List[0]);

			TestTrue(TEXT("RSM-02 on Actor is not pending"), SelectRoot(TEXTVIEW("RSM-02"), FName("Actor"), FName("Stock"), None, None, List).Root == ENetPhysRoot::Main);
			TestTrue(TEXT("TCK-01 under CadenceFixed is pending on every host"), SelectRoot(TEXTVIEW("TCK-01"), FName("Actor"), FName("CadenceFixed"), None, None, List).Root == ENetPhysRoot::Pending);
			TestTrue(TEXT("TCK-01 under Stock is not pending"), SelectRoot(TEXTVIEW("TCK-01"), NAME_None, FName("Stock"), None, None, List).Root == ENetPhysRoot::Main);
			TestTrue(TEXT("an id that only starts like a listed one is not pending"), SelectRoot(TEXTVIEW("RSM-020"), FName("Entity"), FName("Stock"), None, None, List).Root == ENetPhysRoot::Main);
		});

		It("routes a case to the pending root when its host lacks a capability it needs", [this]()
		{
			const ENetPhysHostCapability Needs = ENetPhysHostCapability::Body | ENetPhysHostCapability::ModePerBody;
			const FNetPhysRouting Routing = SelectRoot(TEXTVIEW("MOD-01"), FName("Entity"), FName("Stock"), Needs, ENetPhysHostCapability::Body, TConstArrayView<FNetPhysPendingEntry>());
			TestTrue(TEXT("root is the pending root"), Routing.Root == ENetPhysRoot::Pending);
			TestTrue(TEXT("the missing capability is named"), Routing.MissingCapabilities == ENetPhysHostCapability::ModePerBody);
			TestNull(TEXT("no entry"), Routing.Entry);
		});

		It("reads the case id that leads a case name", [this]()
		{
			TestTrue(TEXT("id of a name with a title"), GetCaseId(TEXTVIEW("RSM-02 One forced divergence")).Equals(TEXTVIEW("RSM-02")));
			TestTrue(TEXT("id of a bare id"), GetCaseId(TEXTVIEW("RSM-02")).Equals(TEXTVIEW("RSM-02")));
		});
	});

	Describe("Settings", [this]()
	{
		It("fails on an unknown console variable and skips one that is optional", [this]()
		{
			FScopedNetPhysicsSettings Settings;
			TestFalse(TEXT("strict set of an unknown name"), Settings.SetInt(TEXT("netphys.Test.NoSuchVariable"), 1));
			TestEqual(TEXT("errors after the strict set"), Settings.GetErrors().Num(), 1);
			TestFalse(TEXT("optional set of an unknown name"), Settings.SetStringIfPresent(TEXT("netphys.Test.NoSuchVariable"), TEXT("1")));
			TestEqual(TEXT("errors after the optional set"), Settings.GetErrors().Num(), 1);
		});

		It("puts int and float console variables back exactly", [this]()
		{
			const int32 IntervalBefore = GetIntCVar(TEXT("np2.TickOffsetUpdateIntervalTime"));
			const float DilationBefore = GetFloatCVar(TEXT("np2.TimeDilationAmount"));
			{
				FScopedNetPhysicsSettings Settings;
				TestTrue(TEXT("int set"), Settings.SetInt(TEXT("np2.TickOffsetUpdateIntervalTime"), IntervalBefore + 7));
				TestTrue(TEXT("float set"), Settings.SetFloat(TEXT("np2.TimeDilationAmount"), 0.123456789f));
				TestEqual(TEXT("int while set"), GetIntCVar(TEXT("np2.TickOffsetUpdateIntervalTime")), IntervalBefore + 7);
				TestEqual(TEXT("float while set"), GetFloatCVar(TEXT("np2.TimeDilationAmount")), 0.123456789f, 0.0f);
				TestTrue(TEXT("no errors"), Settings.GetErrors().IsEmpty());
			}
			TestEqual(TEXT("int after the scope"), GetIntCVar(TEXT("np2.TickOffsetUpdateIntervalTime")), IntervalBefore);
			TestEqual(TEXT("float after the scope"), GetFloatCVar(TEXT("np2.TimeDilationAmount")), DilationBefore, 0.0f);
		});

		It("refuses a console variable another live scope owns", [this]()
		{
			const int32 IntervalBefore = GetIntCVar(TEXT("np2.TickOffsetUpdateIntervalTime"));
			{
				FScopedNetPhysicsSettings First;
				FScopedNetPhysicsSettings Second;
				TestTrue(TEXT("first scope sets"), First.SetInt(TEXT("np2.TickOffsetUpdateIntervalTime"), IntervalBefore + 1));
				TestFalse(TEXT("second scope is refused"), Second.SetInt(TEXT("np2.TickOffsetUpdateIntervalTime"), IntervalBefore + 2));
				TestEqual(TEXT("the first scope's value stands"), GetIntCVar(TEXT("np2.TickOffsetUpdateIntervalTime")), IntervalBefore + 1);
				TestTrue(TEXT("first scope sets again"), First.SetInt(TEXT("np2.TickOffsetUpdateIntervalTime"), IntervalBefore + 3));
			}
			TestEqual(TEXT("value after both scopes"), GetIntCVar(TEXT("np2.TickOffsetUpdateIntervalTime")), IntervalBefore);
		});

		It("puts the physics settings object and the frame ratio back", [this]()
		{
			const UPhysicsSettings* Object = UPhysicsSettings::Get();
			const bool bAsyncBefore = Object->bTickPhysicsAsync;
			const float StepBefore = Object->AsyncFixedTimeStepSize;
			const bool bPredictionBefore = Object->PhysicsPrediction.bEnablePhysicsPrediction;
			const float LatencyBefore = Object->PhysicsPrediction.MaxSupportedLatencyPrediction;
			const int32 RatioBefore = UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio();
			{
				FScopedNetPhysicsSettings Settings;
				FNetPhysPhysicsSettings Wanted;
				Wanted.bTickPhysicsAsync = !bAsyncBefore;
				Wanted.AsyncFixedTimeStepSize = StepBefore * 0.5f;
				Wanted.PhysicsPrediction.bEnablePhysicsPrediction = !bPredictionBefore;
				Wanted.PhysicsPrediction.MaxSupportedLatencyPrediction = LatencyBefore + 100.0f;
				Settings.ApplyPhysicsSettings(Wanted);
				Settings.SetFrameRatio(2);
				TestEqual(TEXT("async while set"), Object->bTickPhysicsAsync, !bAsyncBefore);
				TestEqual(TEXT("step while set"), Object->AsyncFixedTimeStepSize, StepBefore * 0.5f, 0.0f);
				TestEqual(TEXT("prediction while set"), Object->PhysicsPrediction.bEnablePhysicsPrediction, !bPredictionBefore);
				TestEqual(TEXT("ratio while set"), UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio(), 2);
			}
			TestEqual(TEXT("async after the scope"), Object->bTickPhysicsAsync, bAsyncBefore);
			TestEqual(TEXT("step after the scope"), Object->AsyncFixedTimeStepSize, StepBefore, 0.0f);
			TestEqual(TEXT("prediction after the scope"), Object->PhysicsPrediction.bEnablePhysicsPrediction, bPredictionBefore);
			TestEqual(TEXT("latency after the scope"), Object->PhysicsPrediction.MaxSupportedLatencyPrediction, LatencyBefore, 0.0f);
			TestEqual(TEXT("ratio after the scope"), UE::NetworkPhysicsUtils::GetNetworkPhysicsFrameRatio(), RatioBefore);
		});

		It("has every baseline variable that is not optional", [this]()
		{
			FScopedNetPhysicsSettings Settings;
			TestTrue(TEXT("baseline applied"), Settings.ApplyBaselineCVars());
			TestTrue(*FString::Printf(TEXT("no errors (%s)"), *FString::Join(Settings.GetErrors(), TEXT("; "))), Settings.GetErrors().IsEmpty());
		});
	});

	Describe("Checks", [this]()
	{
		Case(TEXT("KIT-01 A check fails by its condition"), [this]()
		{
			RunCheckPair(/*bMechanismOn*/ true);
		});

		Control(TEXT("KIT-01"), { TEXT("KIT-01.2") }, [this]()
		{
			RunCheckPair(/*bMechanismOn*/ false);
		});

		Control(TEXT("KIT-02"), { TEXT("KIT-01.1"), TEXT("KIT-01.3") }, [this]()
		{
			/** A control that names the wrong checks has to fail, and say which: this one expects that error. */
			AddExpectedMessagePlain(TEXT("Control: KIT-01.1 had to fail and passed; KIT-01.3 had to fail and was not evaluated; KIT-01.2 failed and was not named"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
			RunCheckPair(/*bMechanismOn*/ false);
		});
	});

	Describe("RecorderHash", [this]()
	{
		It("is equal for equal rows and differs with their order", [this]()
		{
			FNetPhysRecorderHash First;
			First.Add(1);
			First.Add(2.5);
			First.Add(TEXTVIEW("row"));
			FNetPhysRecorderHash Same;
			Same.Add(1);
			Same.Add(2.5);
			Same.Add(TEXTVIEW("row"));
			FNetPhysRecorderHash Reordered;
			Reordered.Add(2.5);
			Reordered.Add(1);
			Reordered.Add(TEXTVIEW("row"));
			TestTrue(TEXT("equal rows give an equal hash"), First.GetValue() == Same.GetValue());
			TestTrue(TEXT("reordered rows give another hash"), First.GetValue() != Reordered.GetValue());
			TestEqual(TEXT("rows counted"), First.GetNumRows(), 3);
		});
	});

	Describe("Drivers", [this]()
	{
		It("has the kit's own driver registered", [this]()
		{
			TestTrue(TEXT("Stock is registered"), FNetPhysDriverRegistry::Get().GetNames().Contains(GetStockDriverName()));
			TestTrue(TEXT("Stock can be created"), FNetPhysDriverRegistry::Get().Create(GetStockDriverName()).IsValid());
			TestFalse(TEXT("an unknown driver cannot"), FNetPhysDriverRegistry::Get().Create(FName("NoSuchDriver")).IsValid());
		});
	});

	ForEachDriver([this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("KIT-03 The fixture steps every world once per frame and puts its settings back"), [this, Context]()
		{
			const int32 BlockModeBefore = GetIntCVar(TEXT("p.AsyncPhysicsBlockMode"));
			const float LatencyBefore = UPhysicsSettings::Get()->PhysicsPrediction.MaxSupportedLatencyPrediction;
			if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
			{
				return;
			}
			Check(TEXT("KIT-03.1"), Fixture.NumClients() == 2 && Fixture.GetServerWorld() != nullptr && Fixture.GetClientWorld(0) != nullptr && Fixture.GetClientWorld(1) != nullptr, TEXT("the fixture has a server, an owner and an observer world"));

			const int32 NumFrames = 30;
			const int32 ServerFrameBefore = FNetPhysFixture::GetSolverFrame(Fixture.GetServerWorld());
			const int32 OwnerFrameBefore = FNetPhysFixture::GetSolverFrame(Fixture.GetClientWorld(0));
			Fixture.TickFrames(NumFrames);
			const int32 ServerSteps = FNetPhysFixture::GetSolverFrame(Fixture.GetServerWorld()) - ServerFrameBefore;
			const int32 OwnerSteps = FNetPhysFixture::GetSolverFrame(Fixture.GetClientWorld(0)) - OwnerFrameBefore;
			LogValue(TEXT("ServerSteps"), ServerSteps);
			LogValue(TEXT("OwnerSteps"), OwnerSteps);
			Check(TEXT("KIT-03.2"), ServerSteps == NumFrames, FString::Printf(TEXT("the server solver ran %d steps in %d frames, expected one per frame"), ServerSteps, NumFrames));
			Check(TEXT("KIT-03.3"), Fixture.GetFrames().NumPhysicsThreadSteps(FNetPhysFixture::ServerWorldIndex) == NumFrames, FString::Printf(TEXT("the physics thread recorded %d server steps, expected %d"), Fixture.GetFrames().NumPhysicsThreadSteps(FNetPhysFixture::ServerWorldIndex), NumFrames));

			Fixture.TearDown();
			Check(TEXT("KIT-03.4"), GetIntCVar(TEXT("p.AsyncPhysicsBlockMode")) == BlockModeBefore, TEXT("p.AsyncPhysicsBlockMode is back after teardown"));
			Check(TEXT("KIT-03.5"), UPhysicsSettings::Get()->PhysicsPrediction.MaxSupportedLatencyPrediction == LatencyBefore, TEXT("the supported latency setting is back after teardown"));
			RecorderHash.Add(ServerSteps);
			RecorderHash.Add(OwnerSteps);
		});
	});
}

void FNetPhysKitSpec::RunCheckPair(bool bMechanismOn)
{
	Check(TEXT("KIT-01.1"), true, TEXT("holds whatever the mechanism does"));
	Check(TEXT("KIT-01.2"), bMechanismOn, TEXT("holds only while the mechanism is on"));
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
