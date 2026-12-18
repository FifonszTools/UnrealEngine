// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/ArrayView.h"
#include "Misc/CString.h"
#include "NetPhysTestScenario.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** The ceilings of the Scenario.Gameplay cases under the Stock driver, one table per case, each row written down once from a clean run and not raised afterwards. */
namespace UE::NetPhysics::Tests::GameplayCeilings
{
	using EMeasure = ENetPhysScenarioMeasure;

	/** SC-GPL-01a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl01a[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 4155.1 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 78.81 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 2955.5 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 71.92 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 285.6 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 140.06 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 140.06 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 424.2 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 125.92 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.10 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.47 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.43 },
	};

	/** SC-GPL-01b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl01b[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 1166.18 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 4002.8 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1360.49 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 1165.94 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 4036.7 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 1360.28 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 288.6 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1.29 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 138.81 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 138.81 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 492.2 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 124.89 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1.53 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 1.52 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 7.3 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.16 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.11 },
	};

	/** SC-GPL-02a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl02a[] = {
		{ TEXT("rest"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 26.0 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 25.8 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 23.0 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 22.8 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("travel"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("travel"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("travel"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 80.9 }, { TEXT("travel"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("travel"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("travel"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("travel"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 81.8 }, { TEXT("travel"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("travel"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("travel"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("travel"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 84.3 }, { TEXT("travel"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("travel"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("travel"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("travel"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 85.2 }, { TEXT("travel"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("correct"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("correct"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("correct"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 159.1 }, { TEXT("correct"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("correct"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 89.75 }, { TEXT("correct"), TEXT("Rider"), 0, EMeasure::PullBack, 0.25 }, { TEXT("correct"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 306.5 }, { TEXT("correct"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 90.04 },
		{ TEXT("correct"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("correct"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("correct"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 157.9 }, { TEXT("correct"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("correct"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("correct"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("correct"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 157.9 }, { TEXT("correct"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.62 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 0.60 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-GPL-02b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl02b[] = {
		{ TEXT("rest"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 26.0 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 25.9 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 23.0 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 22.9 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("travel"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("travel"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("travel"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 80.9 }, { TEXT("travel"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("travel"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("travel"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("travel"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 80.9 }, { TEXT("travel"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("travel"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("travel"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("travel"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 84.3 }, { TEXT("travel"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("travel"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("travel"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("travel"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 84.4 }, { TEXT("travel"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("correct"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("correct"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("correct"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 159.1 }, { TEXT("correct"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("correct"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 89.89 }, { TEXT("correct"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("correct"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 310.2 }, { TEXT("correct"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 90.08 },
		{ TEXT("correct"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("correct"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("correct"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 157.9 }, { TEXT("correct"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("correct"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("correct"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("correct"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 157.8 }, { TEXT("correct"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 1.23 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 1.20 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-GPL-03: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl03[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Target"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Target"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Target"), 0, EMeasure::DrawnSpeedSpread, 134.2 }, { TEXT("press"), TEXT("Target"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Target"), 1, EMeasure::HeadCorrection, 89.72 }, { TEXT("press"), TEXT("Target"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Target"), 1, EMeasure::DrawnSpeedSpread, 158.0 }, { TEXT("press"), TEXT("Target"), 1, EMeasure::FirstBeliefError, 86.94 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Target"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::FirstBeliefError, 0.07 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Target"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::FirstBeliefError, 0.55 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::RestDistance, 0.52 },
	};

	/** SC-GPL-04a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl04a[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Target"), 0, EMeasure::HeadCorrection, 89.32 }, { TEXT("press"), TEXT("Target"), 0, EMeasure::PullBack, 89.32 }, { TEXT("press"), TEXT("Target"), 0, EMeasure::DrawnSpeedSpread, 167.4 }, { TEXT("press"), TEXT("Target"), 0, EMeasure::FirstBeliefError, 86.94 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Target"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Target"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Target"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Target"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Target"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Target"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-GPL-04b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl04b[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Target"), 0, EMeasure::HeadCorrection, 70.20 }, { TEXT("press"), TEXT("Target"), 0, EMeasure::PullBack, 70.20 }, { TEXT("press"), TEXT("Target"), 0, EMeasure::DrawnSpeedSpread, 145.1 }, { TEXT("press"), TEXT("Target"), 0, EMeasure::FirstBeliefError, 68.53 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Target"), 1, EMeasure::HeadCorrection, 21.06 }, { TEXT("press"), TEXT("Target"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Target"), 1, EMeasure::DrawnSpeedSpread, 36.7 }, { TEXT("press"), TEXT("Target"), 1, EMeasure::FirstBeliefError, 20.94 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Target"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::FirstBeliefError, 0.38 }, { TEXT("tail"), TEXT("Target"), 0, EMeasure::RestDistance, 0.35 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Target"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::FirstBeliefError, 0.35 }, { TEXT("tail"), TEXT("Target"), 1, EMeasure::RestDistance, 0.33 },
	};

	/** SC-GPL-05a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl05a[] = {
		{ TEXT("press"), TEXT("Inner0"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Inner0"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Inner0"), 0, EMeasure::DrawnSpeedSpread, 203.5 }, { TEXT("press"), TEXT("Inner0"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Inner4"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Inner4"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Inner4"), 0, EMeasure::DrawnSpeedSpread, 203.5 }, { TEXT("press"), TEXT("Inner4"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Outer0"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Outer0"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Outer0"), 0, EMeasure::DrawnSpeedSpread, 117.5 }, { TEXT("press"), TEXT("Outer0"), 0, EMeasure::FirstBeliefError, 0.06 },
		{ TEXT("press"), TEXT("Outer6"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Outer6"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Outer6"), 0, EMeasure::DrawnSpeedSpread, 117.3 }, { TEXT("press"), TEXT("Outer6"), 0, EMeasure::FirstBeliefError, 0.07 },
		{ TEXT("press"), TEXT("Inner0"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Inner0"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Inner0"), 1, EMeasure::DrawnSpeedSpread, 197.9 }, { TEXT("press"), TEXT("Inner0"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Inner4"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Inner4"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Inner4"), 1, EMeasure::DrawnSpeedSpread, 197.9 }, { TEXT("press"), TEXT("Inner4"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Outer0"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Outer0"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Outer0"), 1, EMeasure::DrawnSpeedSpread, 113.3 }, { TEXT("press"), TEXT("Outer0"), 1, EMeasure::FirstBeliefError, 0.06 },
		{ TEXT("press"), TEXT("Outer6"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Outer6"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Outer6"), 1, EMeasure::DrawnSpeedSpread, 113.1 }, { TEXT("press"), TEXT("Outer6"), 1, EMeasure::FirstBeliefError, 0.07 },
		{ TEXT("tail"), TEXT("Inner0"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Inner0"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Inner0"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Inner0"), 0, EMeasure::FirstBeliefError, 0.13 }, { TEXT("tail"), TEXT("Inner0"), 0, EMeasure::RestDistance, 0.07 },
		{ TEXT("tail"), TEXT("Inner4"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Inner4"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Inner4"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Inner4"), 0, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Inner4"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Outer0"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Outer0"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Outer0"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Outer0"), 0, EMeasure::FirstBeliefError, 0.08 }, { TEXT("tail"), TEXT("Outer0"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Outer6"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Outer6"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Outer6"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Outer6"), 0, EMeasure::FirstBeliefError, 0.09 }, { TEXT("tail"), TEXT("Outer6"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Inner0"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Inner0"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Inner0"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Inner0"), 1, EMeasure::FirstBeliefError, 0.13 }, { TEXT("tail"), TEXT("Inner0"), 1, EMeasure::RestDistance, 0.07 },
		{ TEXT("tail"), TEXT("Inner4"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Inner4"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Inner4"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Inner4"), 1, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Inner4"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Outer0"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Outer0"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Outer0"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Outer0"), 1, EMeasure::FirstBeliefError, 0.08 }, { TEXT("tail"), TEXT("Outer0"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Outer6"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Outer6"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Outer6"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Outer6"), 1, EMeasure::FirstBeliefError, 0.09 }, { TEXT("tail"), TEXT("Outer6"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-GPL-05b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl05b[] = {
		{ TEXT("press"), TEXT("Inner0"), 0, EMeasure::HeadCorrection, 160.60 }, { TEXT("press"), TEXT("Inner0"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Inner0"), 0, EMeasure::DrawnSpeedSpread, 321.0 }, { TEXT("press"), TEXT("Inner0"), 0, EMeasure::FirstBeliefError, 149.84 },
		{ TEXT("press"), TEXT("Inner4"), 0, EMeasure::HeadCorrection, 160.86 }, { TEXT("press"), TEXT("Inner4"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Inner4"), 0, EMeasure::DrawnSpeedSpread, 321.6 }, { TEXT("press"), TEXT("Inner4"), 0, EMeasure::FirstBeliefError, 149.82 },
		{ TEXT("press"), TEXT("Outer0"), 0, EMeasure::HeadCorrection, 87.08 }, { TEXT("press"), TEXT("Outer0"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Outer0"), 0, EMeasure::DrawnSpeedSpread, 142.2 }, { TEXT("press"), TEXT("Outer0"), 0, EMeasure::FirstBeliefError, 83.16 },
		{ TEXT("press"), TEXT("Outer6"), 0, EMeasure::HeadCorrection, 87.06 }, { TEXT("press"), TEXT("Outer6"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Outer6"), 0, EMeasure::DrawnSpeedSpread, 142.5 }, { TEXT("press"), TEXT("Outer6"), 0, EMeasure::FirstBeliefError, 83.13 },
		{ TEXT("press"), TEXT("Inner0"), 1, EMeasure::HeadCorrection, 160.60 }, { TEXT("press"), TEXT("Inner0"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Inner0"), 1, EMeasure::DrawnSpeedSpread, 308.3 }, { TEXT("press"), TEXT("Inner0"), 1, EMeasure::FirstBeliefError, 149.84 },
		{ TEXT("press"), TEXT("Inner4"), 1, EMeasure::HeadCorrection, 160.86 }, { TEXT("press"), TEXT("Inner4"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Inner4"), 1, EMeasure::DrawnSpeedSpread, 308.9 }, { TEXT("press"), TEXT("Inner4"), 1, EMeasure::FirstBeliefError, 149.82 },
		{ TEXT("press"), TEXT("Outer0"), 1, EMeasure::HeadCorrection, 87.08 }, { TEXT("press"), TEXT("Outer0"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Outer0"), 1, EMeasure::DrawnSpeedSpread, 135.7 }, { TEXT("press"), TEXT("Outer0"), 1, EMeasure::FirstBeliefError, 83.16 },
		{ TEXT("press"), TEXT("Outer6"), 1, EMeasure::HeadCorrection, 87.06 }, { TEXT("press"), TEXT("Outer6"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Outer6"), 1, EMeasure::DrawnSpeedSpread, 136.0 }, { TEXT("press"), TEXT("Outer6"), 1, EMeasure::FirstBeliefError, 83.13 },
		{ TEXT("tail"), TEXT("Inner0"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Inner0"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Inner0"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Inner0"), 0, EMeasure::FirstBeliefError, 0.12 }, { TEXT("tail"), TEXT("Inner0"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Inner4"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Inner4"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Inner4"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Inner4"), 0, EMeasure::FirstBeliefError, 0.40 }, { TEXT("tail"), TEXT("Inner4"), 0, EMeasure::RestDistance, 0.38 },
		{ TEXT("tail"), TEXT("Outer0"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Outer0"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Outer0"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Outer0"), 0, EMeasure::FirstBeliefError, 0.48 }, { TEXT("tail"), TEXT("Outer0"), 0, EMeasure::RestDistance, 0.43 },
		{ TEXT("tail"), TEXT("Outer6"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Outer6"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Outer6"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Outer6"), 0, EMeasure::FirstBeliefError, 0.47 }, { TEXT("tail"), TEXT("Outer6"), 0, EMeasure::RestDistance, 0.43 },
		{ TEXT("tail"), TEXT("Inner0"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Inner0"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Inner0"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Inner0"), 1, EMeasure::FirstBeliefError, 0.12 }, { TEXT("tail"), TEXT("Inner0"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Inner4"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Inner4"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Inner4"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Inner4"), 1, EMeasure::FirstBeliefError, 0.40 }, { TEXT("tail"), TEXT("Inner4"), 1, EMeasure::RestDistance, 0.38 },
		{ TEXT("tail"), TEXT("Outer0"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Outer0"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Outer0"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Outer0"), 1, EMeasure::FirstBeliefError, 0.48 }, { TEXT("tail"), TEXT("Outer0"), 1, EMeasure::RestDistance, 0.43 },
		{ TEXT("tail"), TEXT("Outer6"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Outer6"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Outer6"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Outer6"), 1, EMeasure::FirstBeliefError, 0.47 }, { TEXT("tail"), TEXT("Outer6"), 1, EMeasure::RestDistance, 0.43 },
	};

	/** SC-GPL-06a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl06a[] = {
		{ TEXT("grab"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("grab"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("grab"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("grab"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("grab"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("grab"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("grab"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 1932.8 }, { TEXT("grab"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("grab"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("grab"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("grab"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("grab"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("grab"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 254.56 }, { TEXT("grab"), TEXT("Prop"), 1, EMeasure::PullBack, 0.05 }, { TEXT("grab"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 447.3 }, { TEXT("grab"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 254.56 },
		{ TEXT("carry"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("carry"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("carry"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 400.7 }, { TEXT("carry"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("carry"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("carry"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("carry"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 401.3 }, { TEXT("carry"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("carry"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 66.37 }, { TEXT("carry"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("carry"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 435.0 }, { TEXT("carry"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 60.79 },
		{ TEXT("carry"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 67.18 }, { TEXT("carry"), TEXT("Prop"), 1, EMeasure::PullBack, 0.05 }, { TEXT("carry"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 413.2 }, { TEXT("carry"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 254.56 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 289.5 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 292.8 }, { TEXT("release"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 135.94 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 135.94 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 537.1 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 122.30 },
		{ TEXT("release"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 137.09 }, { TEXT("release"), TEXT("Prop"), 1, EMeasure::PullBack, 137.06 }, { TEXT("release"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 539.4 }, { TEXT("release"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 122.30 },
		{ TEXT("throw"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("throw"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("throw"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 118.1 }, { TEXT("throw"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("throw"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("throw"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("throw"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 209.1 }, { TEXT("throw"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("throw"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.46 }, { TEXT("throw"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("throw"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 124.7 }, { TEXT("throw"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.48 },
		{ TEXT("throw"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 318.39 }, { TEXT("throw"), TEXT("Prop"), 1, EMeasure::PullBack, 0.05 }, { TEXT("throw"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 847.3 }, { TEXT("throw"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 283.98 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 173.8 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.08 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::RestDistance, 0.07 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.18 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.12 },
		{ TEXT("tail"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 174.4 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 1.58 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::RestDistance, 0.94 },
	};

	/** SC-GPL-06b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl06b[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 194.5 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 115.4 }, { TEXT("press"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 78.81 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 335.1 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 71.92 },
		{ TEXT("press"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Prop"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 159.7 }, { TEXT("press"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 190.6 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 245.9 }, { TEXT("steady"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.10 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 2.24 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.80 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 184.4 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 6.67 },
		{ TEXT("steady"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 8.23 }, { TEXT("steady"), TEXT("Prop"), 1, EMeasure::PullBack, 3.54 }, { TEXT("steady"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 277.7 }, { TEXT("steady"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 27.16 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 199.6 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 238.8 }, { TEXT("release"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.07 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 17.13 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 17.09 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 183.7 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 24.37 },
		{ TEXT("release"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 84.86 }, { TEXT("release"), TEXT("Prop"), 1, EMeasure::PullBack, 69.57 }, { TEXT("release"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 314.3 }, { TEXT("release"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 124.65 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 679.8 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.15 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.12 },
		{ TEXT("tail"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 136.5 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.15 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::RestDistance, 0.10 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 140.61 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 140.61 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 734.6 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 126.45 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 1.08 },
		{ TEXT("tail"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 0.86 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 142.5 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 0.99 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::RestDistance, 0.70 },
	};

	/** SC-GPL-06e: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl06e[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 194.5 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 115.4 }, { TEXT("press"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 78.81 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 352.2 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 71.92 },
		{ TEXT("press"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Prop"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 190.6 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 245.9 }, { TEXT("steady"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.10 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 24.35 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 24.32 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 157.0 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 37.49 },
		{ TEXT("steady"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 118.19 }, { TEXT("steady"), TEXT("Prop"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 489.1 }, { TEXT("steady"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 180.59 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 199.6 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 238.8 }, { TEXT("release"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.07 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 18.37 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 18.14 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 178.7 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 29.09 },
		{ TEXT("release"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 93.10 }, { TEXT("release"), TEXT("Prop"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 261.9 }, { TEXT("release"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 147.18 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 679.8 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.15 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.12 },
		{ TEXT("tail"), TEXT("Prop"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::DrawnSpeedSpread, 136.5 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::FirstBeliefError, 0.15 }, { TEXT("tail"), TEXT("Prop"), 0, EMeasure::RestDistance, 0.10 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 140.65 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 140.65 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 734.6 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 126.48 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 1.08 },
		{ TEXT("tail"), TEXT("Prop"), 1, EMeasure::HeadCorrection, 0.93 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::DrawnSpeedSpread, 142.5 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::FirstBeliefError, 0.99 }, { TEXT("tail"), TEXT("Prop"), 1, EMeasure::RestDistance, 0.70 },
	};

	/** SC-GPL-07a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl07a[] = {
		{ TEXT("press"), TEXT("Body"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Body"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Body"), 0, EMeasure::DrawnSpeedSpread, 213.8 }, { TEXT("press"), TEXT("Body"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Body"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Body"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Body"), 1, EMeasure::DrawnSpeedSpread, 212.3 }, { TEXT("press"), TEXT("Body"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Body"), 0, EMeasure::HeadCorrection, 564.00 }, { TEXT("steady"), TEXT("Body"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Body"), 0, EMeasure::DrawnSpeedSpread, 3017.8 }, { TEXT("steady"), TEXT("Body"), 0, EMeasure::FirstBeliefError, 600.00 },
		{ TEXT("steady"), TEXT("Body"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Body"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Body"), 1, EMeasure::DrawnSpeedSpread, 160.4 }, { TEXT("steady"), TEXT("Body"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Body"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Body"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-GPL-07b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl07b[] = {
		{ TEXT("press"), TEXT("Body"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Body"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Body"), 0, EMeasure::DrawnSpeedSpread, 213.8 }, { TEXT("press"), TEXT("Body"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Body"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Body"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Body"), 1, EMeasure::DrawnSpeedSpread, 212.3 }, { TEXT("press"), TEXT("Body"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Body"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Body"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Body"), 0, EMeasure::DrawnSpeedSpread, 60.7 }, { TEXT("steady"), TEXT("Body"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Body"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Body"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Body"), 1, EMeasure::DrawnSpeedSpread, 59.2 }, { TEXT("steady"), TEXT("Body"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Body"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Body"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-GPL-07c: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl07c[] = {
		{ TEXT("press"), TEXT("Body"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Body"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Body"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Body"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Body"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Body"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Body"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Body"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Body"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Body"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Body"), 0, EMeasure::DrawnSpeedSpread, 109.5 }, { TEXT("steady"), TEXT("Body"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Body"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Body"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Body"), 1, EMeasure::DrawnSpeedSpread, 112.0 }, { TEXT("steady"), TEXT("Body"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Body"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Body"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Body"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Body"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-GPL-08: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl08[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Grenade"), 0, EMeasure::HeadCorrection, 98.97 }, { TEXT("press"), TEXT("Grenade"), 0, EMeasure::PullBack, 0.43 }, { TEXT("press"), TEXT("Grenade"), 0, EMeasure::DrawnSpeedSpread, 405.6 }, { TEXT("press"), TEXT("Grenade"), 0, EMeasure::FirstBeliefError, 109.69 },
		{ TEXT("press"), TEXT("Target0"), 0, EMeasure::HeadCorrection, 0.68 }, { TEXT("press"), TEXT("Target0"), 0, EMeasure::PullBack, 0.41 }, { TEXT("press"), TEXT("Target0"), 0, EMeasure::DrawnSpeedSpread, 150.8 }, { TEXT("press"), TEXT("Target0"), 0, EMeasure::FirstBeliefError, 0.80 },
		{ TEXT("press"), TEXT("Target1"), 0, EMeasure::HeadCorrection, 0.76 }, { TEXT("press"), TEXT("Target1"), 0, EMeasure::PullBack, 0.14 }, { TEXT("press"), TEXT("Target1"), 0, EMeasure::DrawnSpeedSpread, 142.9 }, { TEXT("press"), TEXT("Target1"), 0, EMeasure::FirstBeliefError, 0.64 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Grenade"), 1, EMeasure::HeadCorrection, 346.02 }, { TEXT("press"), TEXT("Grenade"), 1, EMeasure::PullBack, 7.29 }, { TEXT("press"), TEXT("Grenade"), 1, EMeasure::DrawnSpeedSpread, 698.5 }, { TEXT("press"), TEXT("Grenade"), 1, EMeasure::FirstBeliefError, 312.61 },
		{ TEXT("press"), TEXT("Target0"), 1, EMeasure::HeadCorrection, 129.28 }, { TEXT("press"), TEXT("Target0"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Target0"), 1, EMeasure::DrawnSpeedSpread, 202.7 }, { TEXT("press"), TEXT("Target0"), 1, EMeasure::FirstBeliefError, 121.42 },
		{ TEXT("press"), TEXT("Target1"), 1, EMeasure::HeadCorrection, 121.78 }, { TEXT("press"), TEXT("Target1"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Target1"), 1, EMeasure::DrawnSpeedSpread, 187.2 }, { TEXT("press"), TEXT("Target1"), 1, EMeasure::FirstBeliefError, 114.94 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Grenade"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Grenade"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Grenade"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Grenade"), 0, EMeasure::FirstBeliefError, 1.03 }, { TEXT("tail"), TEXT("Grenade"), 0, EMeasure::RestDistance, 1.01 },
		{ TEXT("tail"), TEXT("Target0"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Target0"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Target0"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Target0"), 0, EMeasure::FirstBeliefError, 0.49 }, { TEXT("tail"), TEXT("Target0"), 0, EMeasure::RestDistance, 0.47 },
		{ TEXT("tail"), TEXT("Target1"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Target1"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Target1"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Target1"), 0, EMeasure::FirstBeliefError, 0.65 }, { TEXT("tail"), TEXT("Target1"), 0, EMeasure::RestDistance, 0.63 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Grenade"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Grenade"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Grenade"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Grenade"), 1, EMeasure::FirstBeliefError, 1.16 }, { TEXT("tail"), TEXT("Grenade"), 1, EMeasure::RestDistance, 1.12 },
		{ TEXT("tail"), TEXT("Target0"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Target0"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Target0"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Target0"), 1, EMeasure::FirstBeliefError, 0.58 }, { TEXT("tail"), TEXT("Target0"), 1, EMeasure::RestDistance, 0.55 },
		{ TEXT("tail"), TEXT("Target1"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Target1"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Target1"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Target1"), 1, EMeasure::FirstBeliefError, 0.58 }, { TEXT("tail"), TEXT("Target1"), 1, EMeasure::RestDistance, 0.53 },
	};

	/** SC-GPL-09a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl09a[] = {
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 134.4 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 128.8 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 0.10 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 0.10 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-GPL-09b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl09b[] = {
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::HeadCorrection, 16.83 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 131.2 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 48.54 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::HeadCorrection, 16.83 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 125.0 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 48.54 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 0.51 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::RestDistance, 0.38 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 0.51 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::RestDistance, 0.38 },
	};

	/** SC-GPL-10a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl10a[] = {
		{ TEXT("press"), TEXT("Mover"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Mover"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Mover"), 0, EMeasure::DrawnSpeedSpread, 119.7 }, { TEXT("press"), TEXT("Mover"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 118.9 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Mover"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Mover"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Mover"), 1, EMeasure::DrawnSpeedSpread, 115.9 }, { TEXT("press"), TEXT("Mover"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 115.2 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Mover"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Mover"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Mover"), 0, EMeasure::DrawnSpeedSpread, 135.3 }, { TEXT("steady"), TEXT("Mover"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 135.3 }, { TEXT("steady"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Mover"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Mover"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Mover"), 1, EMeasure::DrawnSpeedSpread, 134.5 }, { TEXT("steady"), TEXT("Mover"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 134.5 }, { TEXT("steady"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Mover"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Mover"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Mover"), 0, EMeasure::DrawnSpeedSpread, 7.7 }, { TEXT("tail"), TEXT("Mover"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Mover"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 7.7 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Mover"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Mover"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Mover"), 1, EMeasure::DrawnSpeedSpread, 9.7 }, { TEXT("tail"), TEXT("Mover"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Mover"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 9.6 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-GPL-10b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl10b[] = {
		{ TEXT("press"), TEXT("Mover"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Mover"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Mover"), 0, EMeasure::DrawnSpeedSpread, 153.5 }, { TEXT("press"), TEXT("Mover"), 0, EMeasure::FirstBeliefError, 0.42 },
		{ TEXT("press"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 154.8 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.60 },
		{ TEXT("press"), TEXT("Mover"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Mover"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Mover"), 1, EMeasure::DrawnSpeedSpread, 154.6 }, { TEXT("press"), TEXT("Mover"), 1, EMeasure::FirstBeliefError, 0.42 },
		{ TEXT("press"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 155.8 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.60 },
		{ TEXT("steady"), TEXT("Mover"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Mover"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Mover"), 0, EMeasure::DrawnSpeedSpread, 160.4 }, { TEXT("steady"), TEXT("Mover"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 160.3 }, { TEXT("steady"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.23 },
		{ TEXT("steady"), TEXT("Mover"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Mover"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Mover"), 1, EMeasure::DrawnSpeedSpread, 159.7 }, { TEXT("steady"), TEXT("Mover"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 159.7 }, { TEXT("steady"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.23 },
		{ TEXT("tail"), TEXT("Mover"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Mover"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Mover"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Mover"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Mover"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.20 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 0.19 },
		{ TEXT("tail"), TEXT("Mover"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Mover"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Mover"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Mover"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Mover"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.20 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 0.19 },
	};

	/** SC-GPL-11a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl11a[] = {
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 134.3 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 0.09 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::HeadCorrection, 89.72 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 158.0 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 86.94 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 0.12 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 0.57 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::RestDistance, 0.48 },
	};

	/** SC-GPL-11b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScGpl11b[] = {
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::HeadCorrection, 89.72 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::PullBack, 89.32 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 159.5 }, { TEXT("press"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 86.94 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::HeadCorrection, 89.72 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 158.1 }, { TEXT("press"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 86.94 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 0.52 }, { TEXT("tail"), TEXT("Box"), 0, EMeasure::RestDistance, 0.43 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 0.52 }, { TEXT("tail"), TEXT("Box"), 1, EMeasure::RestDistance, 0.43 },
	};

	/** No rows for a case that has no table. */
	inline TConstArrayView<FNetPhysScenarioCeiling> Find(const TCHAR* CaseId)
	{
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-01a")) == 0)
		{
			return ScGpl01a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-01b")) == 0)
		{
			return ScGpl01b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-02a")) == 0)
		{
			return ScGpl02a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-02b")) == 0)
		{
			return ScGpl02b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-03")) == 0)
		{
			return ScGpl03;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-04a")) == 0)
		{
			return ScGpl04a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-04b")) == 0)
		{
			return ScGpl04b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-05a")) == 0)
		{
			return ScGpl05a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-05b")) == 0)
		{
			return ScGpl05b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-06a")) == 0)
		{
			return ScGpl06a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-06b")) == 0)
		{
			return ScGpl06b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-06e")) == 0)
		{
			return ScGpl06e;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-07a")) == 0)
		{
			return ScGpl07a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-07b")) == 0)
		{
			return ScGpl07b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-07c")) == 0)
		{
			return ScGpl07c;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-08")) == 0)
		{
			return ScGpl08;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-09a")) == 0)
		{
			return ScGpl09a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-09b")) == 0)
		{
			return ScGpl09b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-10a")) == 0)
		{
			return ScGpl10a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-10b")) == 0)
		{
			return ScGpl10b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-11a")) == 0)
		{
			return ScGpl11a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-GPL-11b")) == 0)
		{
			return ScGpl11b;
		}
		return TConstArrayView<FNetPhysScenarioCeiling>();
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
