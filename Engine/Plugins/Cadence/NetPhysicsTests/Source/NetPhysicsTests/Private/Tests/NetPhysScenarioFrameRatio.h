// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CString.h"
#include "NetPhysFrameRatioRows.h"
#include "NetPhysScenarioFrameRatioCeilings.h"
#include "NetPhysTestScenario.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** The scenes of other scenario groups with clients that step their physics slower than the server: which client is slower, how such a fixture is set up, and what a mixed scene is judged against. */
namespace UE::NetPhysics::Tests::FrameRatioScenes
{

/** The frame ratio of each of a scene's two clients; every client at 1 is the scene as its own group runs it. */
struct FMix
{
	int32 OwnerRatio = 1;
	int32 ObserverRatio = 1;
	/** What the case id and the case name of the mix end with. */
	const TCHAR* Suffix = TEXT("");
	const TCHAR* Title = TEXT("");
	/** The case id of the scene with every client at ratio 1: a client at the server's rate is held to that case's ceilings. */
	const TCHAR* SceneCaseId = TEXT("");

	bool IsMixed() const
	{
		return OwnerRatio > 1 || ObserverRatio > 1;
	}

	int32 GetRatio(int32 ClientIndex) const
	{
		return ClientIndex == FrameRatioRows::OwnerClient ? OwnerRatio : ObserverRatio;
	}
};

inline constexpr int32 NumMixes = 3;

/** The owner alone at ratio 2, the observer alone, and both. */
inline FMix GetMix(int32 MixIndex, const TCHAR* SceneCaseId)
{
	FMix Mix;
	Mix.SceneCaseId = SceneCaseId;
	Mix.OwnerRatio = MixIndex == 1 ? 1 : 2;
	Mix.ObserverRatio = MixIndex == 0 ? 1 : 2;
	Mix.Suffix = MixIndex == 0 ? TEXT("a") : (MixIndex == 1 ? TEXT("b") : TEXT("c"));
	Mix.Title = MixIndex == 0 ? TEXT("the owner at frame ratio 2") : (MixIndex == 1 ? TEXT("the observer at frame ratio 2") : TEXT("both clients at frame ratio 2"));
	return Mix;
}

/** Sets the fixture up as the options ask; for a mix with its clients at their ratios, a slower client holding its packets as many of its own ticks as cover the fixture's lag. */
inline bool SetUpFixture(FNetPhysSpecBase& Spec, const FNetPhysFixtureOptions& Options, const FMix& Mix)
{
	return Mix.IsMixed() ? FrameRatioRows::SetUp(Spec, Options, Mix.OwnerRatio, Mix.ObserverRatio) : Spec.Fixture.SetUp(Spec, Options);
}

/** SetUpFixture and a floor whose top is at height 0. */
inline bool SetUpFixtureWithFloor(FNetPhysSpecBase& Spec, const FNetPhysFixtureOptions& Options, const FMix& Mix)
{
	if (!SetUpFixture(Spec, Options, Mix))
	{
		return false;
	}
	Spec.Fixture.GetHost().SpawnFloor(0.0f);
	return true;
}

/** How many engine frames more than the fixture's lag a client that steps slower than the server is behind: its lag rounded up to whole ticks of its own, and the frames it does not tick on; 0 for every other client. */
inline int32 GetExtraDelayFrames(const FNetPhysFixture& Fixture, int32 ClientIndex)
{
	const int32 Ratio = Fixture.GetWorldFrameRatio(FNetPhysFixture::GetClientWorldIndex(ClientIndex));
	if (Ratio <= 1)
	{
		return 0;
	}
	const int32 LagFrames = static_cast<int32>(Fixture.GetLagFrames());
	return FMath::DivideAndRoundUp(LagFrames, Ratio) * Ratio - LagFrames + Ratio - 1;
}

/** Judges a mixed scene: a client at the server's rate against the rows the scene's own table has for that client, a slower client against the rows the mixed case has for it (check "<CaseId>.Ceilings": every client has rows). */
inline void Judge(FNetPhysSpecBase& Spec, FNetPhysScenario& Scenario, const TCHAR* CaseId, TConstArrayView<FNetPhysScenarioCeiling> SceneCeilings, const FMix& Mix)
{
	const TConstArrayView<FNetPhysScenarioCeiling> SlowCeilings = FrameRatioCeilings::Find(CaseId);
	TArray<FNetPhysScenarioCeiling> Ceilings;
	int32 NumRowsOfClient[2] = { 0, 0 };
	for (int32 ClientIndex = 0; ClientIndex < 2; ++ClientIndex)
	{
		const TConstArrayView<FNetPhysScenarioCeiling> Source = Mix.GetRatio(ClientIndex) > 1 ? SlowCeilings : SceneCeilings;
		for (const FNetPhysScenarioCeiling& Row : Source)
		{
			if (Row.ClientIndex == ClientIndex)
			{
				Ceilings.Add(Row);
				++NumRowsOfClient[ClientIndex];
			}
		}
	}
	Spec.Check(*FString::Printf(TEXT("%s.Ceilings"), CaseId), NumRowsOfClient[0] > 0 && NumRowsOfClient[1] > 0,
		FString::Printf(TEXT("the case has ceilings for both clients: %d rows for client 0 at ratio %d and %d rows for client 1 at ratio %d"), NumRowsOfClient[0], Mix.OwnerRatio, NumRowsOfClient[1], Mix.ObserverRatio));
	Scenario.Judge(CaseId, Ceilings);
}

} // namespace UE::NetPhysics::Tests::FrameRatioScenes

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
