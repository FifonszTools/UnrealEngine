// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceSubsystem.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Logging/LogVerbosity.h"
#include "Misc/AutomationTest.h"
#include "NetPhysCadenceCases.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestSettings.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Cadence and the client physics frame ratio: Cadence stamps frames in solver steps, so it runs at a ratio of 1 alone and says so at any other. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceFrameRatioSpec, "Cadence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** FRT-48a and b: the ratio of the process goes to 2 with Cadence running in every world, and with bReturnToOne back to 1. */
	void RunRatioRefused(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bReturnToOne);
	/** Declares what a world says once when it refuses to run Cadence at a ratio of 2. */
	void ExpectRatioRefusal();
	/** How many worlds of the fixture Cadence runs in. */
	int32 CountEngagedWorlds() const;
END_DEFINE_NETPHYSICS_SPEC(FNetPhysCadenceFrameRatioSpec)

void FNetPhysCadenceFrameRatioSpec::Define()
{
	using namespace UE::NetPhysics::Tests;

	const TArray<FName> CadenceDrivers = CadenceCases::GetCadenceDrivers();
	ForEachDriverOf(CadenceDrivers, [this](const FNetPhysCaseContext& Context)
	{
		Case(TEXT("FRT-48a A frame ratio of 2 keeps Cadence from running"), [this, Context]()
		{
			RunRatioRefused(Context, TEXT("FRT-48a"), /*bReturnToOne*/ false);
		});

		Case(TEXT("FRT-48b Back at a frame ratio of 1 Cadence runs again"), [this, Context]()
		{
			RunRatioRefused(Context, TEXT("FRT-48b"), /*bReturnToOne*/ true);
		});
	});
}

int32 FNetPhysCadenceFrameRatioSpec::CountEngagedWorlds() const
{
	int32 NumEngaged = 0;
	for (int32 WorldIndex = 0; WorldIndex < Fixture.NumWorlds(); ++WorldIndex)
	{
		NumEngaged += UCadenceSubsystem::IsRunning(Fixture.GetWorld(WorldIndex)) ? 1 : 0;
	}
	return NumEngaged;
}

void FNetPhysCadenceFrameRatioSpec::ExpectRatioRefusal()
{
	AddExpectedMessagePlain(TEXT("cadence.Enable=1 but the physics config is invalid"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 0);
	AddExpectedMessagePlain(TEXT("The network physics frame ratio must be 1 (is 2)"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 0);
}

void FNetPhysCadenceFrameRatioSpec::RunRatioRefused(const UE::NetPhysics::Tests::FNetPhysCaseContext& Context, const TCHAR* Id, bool bReturnToOne)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::CadenceCases;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(Context)))
	{
		return;
	}
	if (!Check(*FString::Printf(TEXT("%s.Script"), Id), TickUntilEngaged(Fixture, 120), TEXT("at a frame ratio of 1 Cadence runs in the server world and in every client world within 120 engine frames")))
	{
		return;
	}
	ExpectRatioRefusal();

	/** The one value of the process, as every world of one process reads it. */
	Fixture.GetSettings().SetFrameRatio(2);
	const bool bStoodDown = Fixture.TickUntil([this]() { return CountEngagedWorlds() == 0; }, 30);
	const int32 NumEngagedAtRatioTwo = CountEngagedWorlds();
	LogValue(TEXT("WorldsEngagedAtRatio2"), NumEngagedAtRatioTwo);
	const bool bRefused = Check(*FString::Printf(TEXT("%s.%s"), Id, bReturnToOne ? TEXT("Refused") : TEXT("1")), bStoodDown && NumEngagedAtRatioTwo == 0,
		FString::Printf(TEXT("with the frame ratio at 2 Cadence still runs in %d of the %d worlds after 30 engine frames; expected none, and the reason logged"), NumEngagedAtRatioTwo, Fixture.NumWorlds()));
	RecorderHash.Add(NumEngagedAtRatioTwo);
	if (!bReturnToOne || !bRefused)
	{
		return;
	}

	Fixture.GetSettings().SetFrameRatio(1);
	const bool bEngagedAgain = TickUntilEngaged(Fixture, 120);
	LogValue(TEXT("WorldsEngagedBackAtRatio1"), CountEngagedWorlds());
	Check(*FString::Printf(TEXT("%s.1"), Id), bEngagedAgain, FString::Printf(TEXT("back at a frame ratio of 1 Cadence runs in %d of the %d worlds within 120 engine frames; expected every one, and no warning"), CountEngagedWorlds(), Fixture.NumWorlds()));
	RecorderHash.Add(bEngagedAgain ? 1 : 0);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
