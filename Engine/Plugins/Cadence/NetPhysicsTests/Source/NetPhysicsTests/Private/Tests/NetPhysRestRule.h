// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "CoreTypes.h"
#include "NetPhysTestScenario.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * The rule for the end of a scenario: a body in Resimulation that has come to rest is where the server has it on every client.
 * A case whose bodies do not end so keeps its other checks and leaves the rest check to a case of its own, "<id>r".
 */
namespace UE::NetPhysics::Tests::RestRule
{

/** How far from the server's a resting Resimulation body may be on a client: twice the 1 cm grid of the wire. */
inline constexpr double RestCm = 2.0;
/** What one correction is, and how far a body a client corrects by its measured ping may rest: the 10 cm from which the engine resimulates, against a server position rounded to whole centimetres. */
inline constexpr double ThresholdCm = 11.0;

/** Where the rest check of a running case is judged. */
enum class EPlace : uint8
{
	/** Among the other checks of the case. */
	InCase,
	/** In the case "<id>r": the bodies of this case do not rest where the server has them, and the case judges everything else. */
	InOwnCase,
	/** Here and nothing after it: the running case is an "<id>r". */
	Alone,
};

/** The cases whose Resimulation bodies rest farther than RestCm from the server's on a client; each has its "<id>r". */
inline bool HasRestCaseOfItsOwn(FStringView CaseId)
{
	static const TCHAR* const CaseIds[] = {
		TEXT("SC-INT-02"), TEXT("SC-INT-03"), TEXT("SC-INT-04"), TEXT("SC-INT-06"), TEXT("SC-INT-07"), TEXT("SC-INT-08"),
		TEXT("SC-PWN-05c"), TEXT("SC-PWN-05cp"), TEXT("SC-PWN-10c"), TEXT("SC-PWN-10cp"), TEXT("SC-PWN-11"), TEXT("SC-PWN-11p"), TEXT("SC-PWN-13a"), TEXT("SC-PWN-13ap"), TEXT("SC-PWN-13b"), TEXT("SC-PWN-13bp"),
		TEXT("SC-WLD-04e"), TEXT("SC-WLD-09a"), TEXT("SC-WLD-09b"),
		TEXT("CON-CLU-01c"), TEXT("CON-CLU-02a"), TEXT("CON-CLU-03a"), TEXT("CON-CMC-03a"), TEXT("CON-CMC-03b"),
		TEXT("ROB-02a"), TEXT("ROB-02ap"), TEXT("ROB-02c"), TEXT("ROB-02cp"), TEXT("ROB-04"),
		TEXT("ROB-09a"), TEXT("ROB-09b"), TEXT("ROB-09c"), TEXT("ROB-09d"), TEXT("ROB-09e"), TEXT("ROB-09f"), TEXT("ROB-09g"),
		TEXT("ROB-12a"), TEXT("ROB-12b"), TEXT("ROB-12c"), TEXT("ROB-12d"), TEXT("ROB-12e"), TEXT("ROB-12f"), TEXT("ROB-12h"), TEXT("ROB-12i"), TEXT("ROB-12j"), TEXT("ROB-12k"), TEXT("ROB-12l"), TEXT("ROB-12m"), TEXT("ROB-12n"),
		TEXT("MOV-03a"), TEXT("MOV-11"), TEXT("MOV-12b"), TEXT("SLP-03b"),
	};
	for (const TCHAR* Id : CaseIds)
	{
		if (CaseId.Equals(Id))
		{
			return true;
		}
	}
	return false;
}

inline EPlace GetPlace(FStringView CaseId)
{
	if (HasRestCaseOfItsOwn(CaseId))
	{
		return EPlace::InOwnCase;
	}
	return (CaseId.EndsWith(TEXT('r')) && HasRestCaseOfItsOwn(CaseId.LeftChop(1))) ? EPlace::Alone : EPlace::InCase;
}

/** True when the running case judges its rest check. */
inline bool IsJudgedHere(FStringView CaseId)
{
	return GetPlace(CaseId) != EPlace::InOwnCase;
}

/** True when the running case is an "<id>r" and ends after its rest check. */
inline bool IsJudgedAlone(FStringView CaseId)
{
	return GetPlace(CaseId) == EPlace::Alone;
}

/** Judges where the tracked bodies of a scenario rest, check CheckId, unless the case leaves that to its "<id>r"; true when the running case is that one. OtherLabels: the bodies a client corrects by its measured ping. */
inline bool Judge(FNetPhysScenario& Scenario, FStringView CaseId, const TCHAR* CheckId, TConstArrayView<const TCHAR*> OtherLabels = TConstArrayView<const TCHAR*>())
{
	if (IsJudgedHere(CaseId))
	{
		Scenario.CheckConvergedByBody(CheckId, RestCm, OtherLabels, ThresholdCm);
	}
	return IsJudgedAlone(CaseId);
}

} // namespace UE::NetPhysics::Tests::RestRule

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
