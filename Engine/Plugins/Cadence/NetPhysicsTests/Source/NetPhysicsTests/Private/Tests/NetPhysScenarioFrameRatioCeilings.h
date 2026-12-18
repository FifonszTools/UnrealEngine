// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/ArrayView.h"
#include "Misc/CString.h"
#include "NetPhysTestScenario.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** The ceilings of the slower clients of the mixed-ratio scenes under the Stock driver, one table per case, each row written down once from a clean run and not raised afterwards. */
namespace UE::NetPhysics::Tests::FrameRatioCeilings
{
	using EMeasure = ENetPhysScenarioMeasure;

	/** SC-FRT-01d: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt01d[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 105.08 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 5.22 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::RestDistance, 1.60 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 119.30 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 2.77 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::RestDistance, 2.18 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 27.68 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 120.10 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 24.61 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::RestDistance, 6.89 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::HeadCorrection, 27.60 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 88.07 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 24.64 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::RestDistance, 3.90 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 21.98 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 21.60 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 273.70 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 19.66 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::RestDistance, 5.94 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::HeadCorrection, 22.53 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 150.66 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 23.09 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::RestDistance, 13.06 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 9.79 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 9.09 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.11 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 13.31 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 12.97 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::RestDistance, 0.60 },
	};

	/** SC-FRT-01e: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt01e[] = {
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 72.40 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 219.22 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 69.28 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::RestDistance, 5.22 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::HeadCorrection, 16.82 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 150.29 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 5.54 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::RestDistance, 5.54 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 29.02 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 121.83 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 25.96 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::RestDistance, 8.06 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::HeadCorrection, 28.76 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 81.53 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 25.79 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::RestDistance, 4.42 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 175.75 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 175.02 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 320.94 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 139.28 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::RestDistance, 8.81 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::HeadCorrection, 23.78 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 126.81 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 22.39 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::RestDistance, 3.99 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 12.31 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 11.73 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.13 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 5.00 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 4.41 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::RestDistance, 0.63 },
	};

	/** SC-FRT-01f: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt01f[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 105.08 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 5.22 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::RestDistance, 1.60 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 119.30 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 2.77 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::RestDistance, 2.18 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 72.40 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 224.29 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 69.28 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::RestDistance, 2.94 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::HeadCorrection, 16.82 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 144.62 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 3.27 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::RestDistance, 3.27 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 27.68 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 120.10 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 24.61 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::RestDistance, 6.89 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::HeadCorrection, 27.60 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 88.07 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 24.64 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::RestDistance, 3.90 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 29.02 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 120.21 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 25.96 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::RestDistance, 6.89 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::HeadCorrection, 28.76 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 88.41 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 25.79 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::RestDistance, 3.90 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 21.98 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 21.60 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 273.70 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 19.66 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::RestDistance, 5.94 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::HeadCorrection, 22.53 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 150.66 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 23.09 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::RestDistance, 13.06 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 175.75 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 175.02 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 269.73 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 139.28 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::RestDistance, 7.64 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::HeadCorrection, 23.78 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 146.09 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 22.39 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::RestDistance, 4.01 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 9.79 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 9.09 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.11 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 13.31 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 12.97 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::RestDistance, 0.60 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 12.33 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 11.73 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.13 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 5.00 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 4.34 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::RestDistance, 0.60 },
	};

	/** SC-FRT-02a: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt02a[] = {
		{ TEXT("press"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 31.70 },
		{ TEXT("press"), TEXT("PawnA"), 0, EMeasure::PullBack, 31.70 },
		{ TEXT("press"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 141.69 },
		{ TEXT("press"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 11.05 },
		{ TEXT("press"), TEXT("PawnA"), 0, EMeasure::RestDistance, 1.87 },
		{ TEXT("press"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 41.69 },
		{ TEXT("press"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 79.39 },
		{ TEXT("press"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 58.77 },
		{ TEXT("press"), TEXT("PawnB"), 0, EMeasure::RestDistance, 2.78 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::HeadCorrection, 31.61 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::PullBack, 31.55 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 117.10 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 11.04 },
		{ TEXT("press"), TEXT("Box"), 0, EMeasure::RestDistance, 2.57 },
		{ TEXT("steady"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("steady"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 5.00 },
		{ TEXT("steady"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 2.45 },
		{ TEXT("steady"), TEXT("PawnA"), 0, EMeasure::RestDistance, 2.14 },
		{ TEXT("steady"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("steady"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 5.00 },
		{ TEXT("steady"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 4.27 },
		{ TEXT("steady"), TEXT("PawnB"), 0, EMeasure::RestDistance, 4.27 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 5.00 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 3.74 },
		{ TEXT("steady"), TEXT("Box"), 0, EMeasure::RestDistance, 2.96 },
		{ TEXT("release"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("release"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 9.94 },
		{ TEXT("release"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 8.79 },
		{ TEXT("release"), TEXT("PawnA"), 0, EMeasure::RestDistance, 7.16 },
		{ TEXT("release"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("release"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 11.70 },
		{ TEXT("release"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 10.45 },
		{ TEXT("release"), TEXT("PawnB"), 0, EMeasure::RestDistance, 8.80 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 11.52 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 9.56 },
		{ TEXT("release"), TEXT("Box"), 0, EMeasure::RestDistance, 7.99 },
		{ TEXT("tail"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 7.78 },
		{ TEXT("tail"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 7.31 },
		{ TEXT("tail"), TEXT("PawnA"), 0, EMeasure::RestDistance, 0.62 },
		{ TEXT("tail"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 8.27 },
		{ TEXT("tail"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 8.90 },
		{ TEXT("tail"), TEXT("PawnB"), 0, EMeasure::RestDistance, 0.43 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::DrawnSpeedSpread, 7.36 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::FirstBeliefError, 8.25 },
		{ TEXT("tail"), TEXT("Box"), 0, EMeasure::RestDistance, 0.54 },
	};

	/** SC-FRT-02b: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt02b[] = {
		{ TEXT("press"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 88.70 },
		{ TEXT("press"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 159.38 },
		{ TEXT("press"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 88.94 },
		{ TEXT("press"), TEXT("PawnA"), 1, EMeasure::RestDistance, 3.03 },
		{ TEXT("press"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 18.51 },
		{ TEXT("press"), TEXT("PawnB"), 1, EMeasure::PullBack, 18.49 },
		{ TEXT("press"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 94.96 },
		{ TEXT("press"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 4.29 },
		{ TEXT("press"), TEXT("PawnB"), 1, EMeasure::RestDistance, 2.09 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::HeadCorrection, 36.14 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 71.89 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 19.61 },
		{ TEXT("press"), TEXT("Box"), 1, EMeasure::RestDistance, 3.75 },
		{ TEXT("steady"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("steady"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 5.00 },
		{ TEXT("steady"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 2.88 },
		{ TEXT("steady"), TEXT("PawnA"), 1, EMeasure::RestDistance, 2.00 },
		{ TEXT("steady"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("steady"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 5.00 },
		{ TEXT("steady"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 2.13 },
		{ TEXT("steady"), TEXT("PawnB"), 1, EMeasure::RestDistance, 1.93 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 5.00 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 3.88 },
		{ TEXT("steady"), TEXT("Box"), 1, EMeasure::RestDistance, 3.76 },
		{ TEXT("release"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("release"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 14.90 },
		{ TEXT("release"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 10.19 },
		{ TEXT("release"), TEXT("PawnA"), 1, EMeasure::RestDistance, 9.06 },
		{ TEXT("release"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("release"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 14.46 },
		{ TEXT("release"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 10.05 },
		{ TEXT("release"), TEXT("PawnB"), 1, EMeasure::RestDistance, 8.48 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 14.46 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 10.30 },
		{ TEXT("release"), TEXT("Box"), 1, EMeasure::RestDistance, 8.53 },
		{ TEXT("tail"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 10.04 },
		{ TEXT("tail"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 9.15 },
		{ TEXT("tail"), TEXT("PawnA"), 1, EMeasure::RestDistance, 0.37 },
		{ TEXT("tail"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 7.39 },
		{ TEXT("tail"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 8.82 },
		{ TEXT("tail"), TEXT("PawnB"), 1, EMeasure::RestDistance, 0.26 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::DrawnSpeedSpread, 9.40 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::FirstBeliefError, 8.84 },
		{ TEXT("tail"), TEXT("Box"), 1, EMeasure::RestDistance, 1.10 },
	};

	/** SC-FRT-01a: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt01a[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 122.77 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 4.93 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::RestDistance, 4.93 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 15.14 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 15.14 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 250.28 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 17.13 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::RestDistance, 4.38 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 268.62 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 7.25 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::RestDistance, 3.43 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 20.64 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 3.68 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 96.67 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 17.33 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.11 },
	};

	/** SC-FRT-01ap: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt01ap[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 122.77 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 4.93 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::RestDistance, 4.93 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 15.14 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 15.14 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 250.28 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 17.13 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::RestDistance, 4.38 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 268.62 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 7.25 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::RestDistance, 3.43 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 20.64 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 3.68 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 96.67 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 17.33 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.11 },
	};

	/** SC-FRT-01b: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt01b[] = {
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 60.65 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 249.53 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 50.13 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::RestDistance, 3.27 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 15.10 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 15.10 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 247.43 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 17.45 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::RestDistance, 3.41 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 150.56 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 150.56 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 576.35 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 119.43 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::RestDistance, 9.04 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 16.06 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 11.53 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 76.67 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 20.26 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.13 },
	};

	/** SC-FRT-01bp: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt01bp[] = {
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 60.65 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 249.53 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 50.13 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::RestDistance, 3.27 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 15.10 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 15.10 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 247.43 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 17.45 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::RestDistance, 3.41 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 150.56 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 150.56 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 576.35 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 119.43 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::RestDistance, 9.04 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 16.06 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 11.53 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 76.67 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 20.26 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.13 },
	};

	/** SC-FRT-01c: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt01c[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 122.77 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 4.93 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::RestDistance, 4.93 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 60.65 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 223.03 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 50.13 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::RestDistance, 2.74 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 15.14 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 15.14 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 250.28 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 17.13 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::RestDistance, 4.38 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 15.10 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 15.10 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 250.04 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 17.45 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::RestDistance, 2.85 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 268.62 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 7.25 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::RestDistance, 3.43 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 150.56 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 150.56 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 571.87 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 119.43 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::RestDistance, 7.91 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 20.64 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 3.68 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 96.67 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 17.33 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.11 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 16.06 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 11.53 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 96.37 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 20.26 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.10 },
	};

	/** SC-FRT-01cp: 1.5 times what the first clean run measured for its clients at frame ratio 2, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScFrt01cp[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 122.77 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 4.93 },
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::RestDistance, 4.93 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 60.65 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 223.03 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 50.13 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::RestDistance, 2.74 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 15.14 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 15.14 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 250.28 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 17.13 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::RestDistance, 4.38 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 15.10 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 15.10 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 250.04 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 17.45 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::RestDistance, 2.85 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 268.62 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 7.25 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::RestDistance, 3.43 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 150.56 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 150.56 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 571.87 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 119.43 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::RestDistance, 7.91 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 20.64 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 3.68 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 96.67 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 17.33 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.11 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 16.06 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 11.53 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 96.37 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 20.26 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.10 },
	};

	/** The rows of the clients of one case that step slower than the server; empty for a case without a table. */
	inline TConstArrayView<FNetPhysScenarioCeiling> Find(const TCHAR* CaseId)
	{
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-01d")) == 0)
		{
			return ScFrt01d;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-01e")) == 0)
		{
			return ScFrt01e;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-01f")) == 0)
		{
			return ScFrt01f;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-02a")) == 0)
		{
			return ScFrt02a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-02b")) == 0)
		{
			return ScFrt02b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-01a")) == 0)
		{
			return ScFrt01a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-01ap")) == 0)
		{
			return ScFrt01ap;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-01b")) == 0)
		{
			return ScFrt01b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-01bp")) == 0)
		{
			return ScFrt01bp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-01c")) == 0)
		{
			return ScFrt01c;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-FRT-01cp")) == 0)
		{
			return ScFrt01cp;
		}
		return TConstArrayView<FNetPhysScenarioCeiling>();
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
