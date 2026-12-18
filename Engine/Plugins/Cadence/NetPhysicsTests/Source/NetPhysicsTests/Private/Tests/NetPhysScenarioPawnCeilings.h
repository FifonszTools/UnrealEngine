// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/ArrayView.h"
#include "Misc/CString.h"
#include "NetPhysTestScenario.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** The ceilings of the Scenario.Pawn cases under the Stock driver, one table per case, each row written down once from a clean run and not raised afterwards. */
namespace UE::NetPhysics::Tests::PawnCeilings
{
	using EMeasure = ENetPhysScenarioMeasure;

	/** SC-PWN-01: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn01[] = {
		{ TEXT("idle"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("idle"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-01b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn01b[] = {
		{ TEXT("idle"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("idle"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-01bp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn01bp[] = {
		{ TEXT("idle"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("idle"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-01c: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn01c[] = {
		{ TEXT("idle"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("idle"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-01cp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn01cp[] = {
		{ TEXT("idle"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("idle"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-01p: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn01p[] = {
		{ TEXT("idle"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("idle"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("idle"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-02: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn02[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 130.9 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 235.3 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 263.0 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 263.0 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.72 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 289.5 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 117.41 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 117.41 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 495.8 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 105.85 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 72.2 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.12 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.07 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 77.1 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.34 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.28 },
	};

	/** SC-PWN-02p: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn02p[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 130.9 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 224.6 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 263.0 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 263.0 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.72 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 289.5 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 117.41 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 117.41 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 495.8 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 105.85 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 72.2 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.12 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.07 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 77.1 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.34 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.28 },
	};

	/** SC-PWN-03: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn03[] = {
		{ TEXT("taps"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("taps"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("taps"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 50.1 }, { TEXT("taps"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.11 },
		{ TEXT("taps"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 2.73 }, { TEXT("taps"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("taps"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 48.2 }, { TEXT("taps"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 25.80 },
		{ TEXT("pulses"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("pulses"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("pulses"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 139.2 }, { TEXT("pulses"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.15 },
		{ TEXT("pulses"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 168.30 }, { TEXT("pulses"), TEXT("Pawn"), 1, EMeasure::PullBack, 168.30 }, { TEXT("pulses"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 513.0 }, { TEXT("pulses"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 146.86 },
		{ TEXT("reversals"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("reversals"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("reversals"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 235.9 }, { TEXT("reversals"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.19 },
		{ TEXT("reversals"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 283.73 }, { TEXT("reversals"), TEXT("Pawn"), 1, EMeasure::PullBack, 283.73 }, { TEXT("reversals"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 476.2 }, { TEXT("reversals"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 253.71 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 101.9 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.21 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.18 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 168.12 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 168.11 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 406.4 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 222.98 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.18 },
	};

	/** SC-PWN-03p: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn03p[] = {
		{ TEXT("taps"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("taps"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("taps"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 50.1 }, { TEXT("taps"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.11 },
		{ TEXT("taps"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 2.77 }, { TEXT("taps"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("taps"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 48.2 }, { TEXT("taps"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 25.98 },
		{ TEXT("pulses"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("pulses"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("pulses"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 139.2 }, { TEXT("pulses"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.15 },
		{ TEXT("pulses"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 168.30 }, { TEXT("pulses"), TEXT("Pawn"), 1, EMeasure::PullBack, 168.30 }, { TEXT("pulses"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 513.0 }, { TEXT("pulses"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 146.86 },
		{ TEXT("reversals"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("reversals"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("reversals"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 235.9 }, { TEXT("reversals"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.19 },
		{ TEXT("reversals"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 283.73 }, { TEXT("reversals"), TEXT("Pawn"), 1, EMeasure::PullBack, 283.73 }, { TEXT("reversals"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 476.2 }, { TEXT("reversals"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 253.71 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 101.9 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.21 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.18 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 168.12 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 168.11 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 406.4 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 222.98 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.18 },
	};

	/** SC-PWN-04a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn04a[] = {
		{ TEXT("jump"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 159.1 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.06 },
		{ TEXT("jump"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 154.9 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.06 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-04ap: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn04ap[] = {
		{ TEXT("jump"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 159.1 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.06 },
		{ TEXT("jump"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 154.9 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.06 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-04b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn04b[] = {
		{ TEXT("jump"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 159.1 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.07 },
		{ TEXT("jump"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 136.84 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 219.3 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 128.33 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.10 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.08 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-04bp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn04bp[] = {
		{ TEXT("jump"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 159.1 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.07 },
		{ TEXT("jump"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 136.84 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 219.3 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 128.33 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.10 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.08 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-04c: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn04c[] = {
		{ TEXT("jump"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 193.7 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("jump"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 188.0 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.25 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.25 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-04cp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn04cp[] = {
		{ TEXT("jump"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 193.7 }, { TEXT("jump"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("jump"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 188.0 }, { TEXT("jump"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.25 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.25 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-05a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn05a[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 130.9 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 235.3 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 244.5 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 243.8 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.44 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.07 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.30 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.09 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.27 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.22 },
	};

	/** SC-PWN-05ap: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn05ap[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 130.9 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 224.6 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 244.5 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 243.8 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.44 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.07 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.30 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.09 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.27 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.22 },
	};

	/** SC-PWN-05b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn05b[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 130.9 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 235.3 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 120.5 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 111.1 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.23 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 244.5 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 117.45 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 91.59 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 428.0 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 105.65 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 104.2 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.12 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.11 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 23.46 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 6.47 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 105.8 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 21.76 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 1.75 },
	};

	/** SC-PWN-05bp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn05bp[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 130.9 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 224.6 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 120.5 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 111.1 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.23 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 244.5 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 117.45 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 91.59 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 428.0 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 105.65 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 104.2 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.12 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.11 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 23.46 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 6.47 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 105.8 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 21.76 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 1.75 },
	};

	/** SC-PWN-05c: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn05c[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 130.9 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 235.3 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 120.5 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 111.1 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.23 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 241.8 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 117.45 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 91.59 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 425.7 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 105.65 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 135.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 12.12 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.86 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 132.8 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 13.67 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 5.17 },
	};

	/** SC-PWN-05cp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn05cp[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 130.9 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 224.6 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 120.5 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 111.1 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.23 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 241.8 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 117.45 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 91.59 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 425.7 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 105.65 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 135.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 12.12 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.86 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 132.8 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 13.67 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 5.17 },
	};

	/** SC-PWN-06: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn06[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 183.9 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 20.92 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 67.0 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 11.07 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 74.69 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 74.69 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 127.0 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 104.78 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 74.67 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 74.67 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 160.3 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 104.88 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 59.94 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 59.94 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 216.4 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 91.07 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 186.34 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 186.34 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 333.1 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 161.94 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.51 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.41 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.56 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.51 },
	};

	/** SC-PWN-06p: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn06p[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 183.9 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 20.92 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 85.0 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 11.07 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 74.69 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 74.69 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 127.0 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 104.78 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 74.67 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 74.67 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 135.2 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 104.88 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 59.94 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 59.94 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 216.4 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 91.07 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 186.34 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 186.34 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 333.1 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 161.94 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.51 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.41 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.56 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.51 },
	};

	/** SC-PWN-07a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn07a[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 85.8 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 79.8 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 31.45 },
		{ TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 272.9 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 4.69 },
		{ TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 77.3 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("recover"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 17.16 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 302.6 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 16.71 },
		{ TEXT("recover"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 263.0 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.73 },
		{ TEXT("late"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 67.4 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.30 },
		{ TEXT("late"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 61.5 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.87 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 302.5 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.47 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 127.61 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 127.61 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 518.4 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 114.32 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 135.9 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.65 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.61 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 131.3 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.16 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.15 },
	};

	/** SC-PWN-07ap: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn07ap[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 85.8 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 81.1 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 29.35 },
		{ TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 273.1 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 4.67 },
		{ TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 67.4 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("recover"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 17.14 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 302.6 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 16.69 },
		{ TEXT("recover"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 263.0 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.73 },
		{ TEXT("late"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 67.4 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.30 },
		{ TEXT("late"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 61.5 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.87 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 302.5 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.47 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 127.61 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 127.61 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 518.4 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 114.32 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 135.9 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.65 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.61 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 131.3 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.16 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.15 },
	};

	/** SC-PWN-07b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn07b[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 85.8 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 79.8 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 31.45 },
		{ TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 40.4 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 77.3 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 43.97 },
		{ TEXT("recover"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 231.5 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("recover"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 235.3 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("late"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 56.3 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("late"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 56.4 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.80 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 266.4 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 129.36 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 129.36 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 514.1 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 117.58 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 121.8 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 123.4 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.58 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.55 },
	};

	/** SC-PWN-07bp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn07bp[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 85.8 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 81.1 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 29.35 },
		{ TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 40.4 }, { TEXT("hitch"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 67.4 }, { TEXT("hitch"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 40.30 },
		{ TEXT("recover"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 231.5 }, { TEXT("recover"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("recover"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 235.3 }, { TEXT("recover"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("late"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 56.3 }, { TEXT("late"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("late"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 56.4 }, { TEXT("late"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.80 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 266.4 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 129.36 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 129.36 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 514.1 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 117.58 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 121.8 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 123.4 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.58 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.55 },
	};

	/** SC-PWN-08a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn08a[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 133.4 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 29.44 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 181.0 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 28.25 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 265.2 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 265.2 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.14 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 291.6 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 52.50 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 52.50 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 370.8 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 49.73 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 77.8 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 72.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.80 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.78 },
	};

	/** SC-PWN-08ap: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn08ap[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 133.3 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 27.65 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 178.2 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 26.66 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 265.3 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 265.2 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.72 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 294.2 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 57.58 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 57.58 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 381.1 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 54.12 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 72.7 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 64.9 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.86 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.86 },
	};

	/** SC-PWN-08b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn08b[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.73 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 117.42 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 117.42 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 105.85 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.13 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.06 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.32 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.30 },
	};

	/** SC-PWN-08bp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn08bp[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.73 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 117.42 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 117.42 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 105.85 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.13 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.06 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.32 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.30 },
	};

	/** SC-PWN-08c: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn08c[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 60.76 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 56.49 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.70 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 140.71 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 140.71 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 127.49 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.12 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.10 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.39 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.36 },
	};

	/** SC-PWN-08cp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn08cp[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 60.76 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 56.49 },
		{ TEXT("steady"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("steady"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.70 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 140.71 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 140.71 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 127.49 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.12 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.10 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.39 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.36 },
	};

	/** SC-PWN-09a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn09a[] = {
		{ TEXT("ride"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 114.7 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 114.7 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 114.8 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 114.8 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-09ap: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn09ap[] = {
		{ TEXT("ride"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 114.7 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 114.7 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 114.8 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 114.8 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-09b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn09b[] = {
		{ TEXT("wait"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("wait"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("wait"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 117.0 }, { TEXT("wait"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("wait"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("wait"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("wait"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 116.8 }, { TEXT("wait"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("wait"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("wait"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("wait"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 117.3 }, { TEXT("wait"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("wait"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("wait"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("wait"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 117.1 }, { TEXT("wait"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 40.1 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.54 },
		{ TEXT("press"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 126.3 }, { TEXT("release"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 93.2 }, { TEXT("release"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 6.66 }, { TEXT("release"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 143.0 }, { TEXT("release"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 29.00 },
		{ TEXT("release"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 94.6 }, { TEXT("release"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("back"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("back"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("back"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 41.5 }, { TEXT("back"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("back"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("back"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("back"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 20.7 }, { TEXT("back"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("back"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("back"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("back"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 22.8 }, { TEXT("back"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.42 },
		{ TEXT("back"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("back"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("back"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 21.8 }, { TEXT("back"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 116.8 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 115.5 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 19.40 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::PullBack, 19.39 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 127.0 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 19.82 },
		{ TEXT("rest"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 115.1 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.19 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 0.16 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-09bp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn09bp[] = {
		{ TEXT("wait"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("wait"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("wait"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 117.0 }, { TEXT("wait"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("wait"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("wait"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("wait"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 116.8 }, { TEXT("wait"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("wait"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("wait"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("wait"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 117.3 }, { TEXT("wait"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("wait"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("wait"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("wait"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 117.1 }, { TEXT("wait"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 40.1 }, { TEXT("press"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.54 },
		{ TEXT("press"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("press"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 126.3 }, { TEXT("release"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 93.2 }, { TEXT("release"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 6.66 }, { TEXT("release"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 143.0 }, { TEXT("release"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 29.00 },
		{ TEXT("release"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 94.6 }, { TEXT("release"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("back"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("back"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("back"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 41.5 }, { TEXT("back"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("back"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("back"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("back"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 20.7 }, { TEXT("back"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("back"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("back"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("back"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 22.8 }, { TEXT("back"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.42 },
		{ TEXT("back"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("back"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("back"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 21.8 }, { TEXT("back"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 116.8 }, { TEXT("rest"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 115.5 }, { TEXT("rest"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("rest"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 19.40 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::PullBack, 19.39 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 127.0 }, { TEXT("rest"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 19.82 },
		{ TEXT("rest"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 115.1 }, { TEXT("rest"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.19 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 0.16 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-09c: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn09c[] = {
		{ TEXT("ride"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 41.8 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 41.8 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-09cp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn09cp[] = {
		{ TEXT("ride"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 41.8 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 41.8 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("ride"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 0.06 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-10a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn10a[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 198.3 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 254.0 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 6877.3 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 4788.7 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.53 },
		{ TEXT("after"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 129.9 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("after"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 130.0 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 284.3 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 116.36 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 116.36 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 413.1 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 104.92 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.07 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.57 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.51 },
	};

	/** SC-PWN-10ap: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn10ap[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 198.3 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 247.5 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 6877.3 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 4788.7 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.53 },
		{ TEXT("after"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 129.9 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("after"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 130.0 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 284.3 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 116.36 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 116.36 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 413.1 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 104.92 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.07 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.57 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.51 },
	};

	/** SC-PWN-10b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn10b[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 198.3 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 254.0 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 1322.50 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::PullBack, 555.59 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5826.7 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1314.52 },
		{ TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 1322.62 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::PullBack, 555.94 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5811.7 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 1314.64 },
		{ TEXT("after"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 128.9 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.82 },
		{ TEXT("after"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 128.9 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.82 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 289.2 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.95 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 115.92 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 115.92 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 493.3 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 104.50 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 47.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1.07 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 1.04 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 51.4 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.88 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.77 },
	};

	/** SC-PWN-10bp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn10bp[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 198.3 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 247.5 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 1322.50 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::PullBack, 555.59 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5826.7 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1314.52 },
		{ TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 1322.62 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::PullBack, 555.94 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5811.7 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 1314.64 },
		{ TEXT("after"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 128.9 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.82 },
		{ TEXT("after"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 128.9 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.82 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 289.2 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.95 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 115.92 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 115.92 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 493.3 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 104.50 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 47.0 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1.07 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 1.04 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 51.4 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.88 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.77 },
	};

	/** SC-PWN-10c: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn10c[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 198.3 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 254.0 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 1336.68 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::PullBack, 588.51 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5855.1 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1314.52 },
		{ TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 1336.81 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::PullBack, 588.86 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5835.0 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 1314.64 },
		{ TEXT("after"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 128.9 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1.84 },
		{ TEXT("after"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 128.9 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 1.84 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 289.2 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 2.68 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 125.94 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 125.94 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 518.3 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 114.16 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 46.8 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 3.18 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 3.13 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 51.1 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.71 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.61 },
	};

	/** SC-PWN-10cp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn10cp[] = {
		{ TEXT("press"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 198.3 }, { TEXT("press"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 0.05 },
		{ TEXT("press"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 247.5 }, { TEXT("press"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 1336.68 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::PullBack, 588.51 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 5855.1 }, { TEXT("respawn"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1314.52 },
		{ TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 1336.81 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::PullBack, 588.86 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 5835.0 }, { TEXT("respawn"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 1314.64 },
		{ TEXT("after"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 128.9 }, { TEXT("after"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 1.84 },
		{ TEXT("after"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 128.9 }, { TEXT("after"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 1.84 },
		{ TEXT("release"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 289.2 }, { TEXT("release"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 2.68 },
		{ TEXT("release"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 125.94 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::PullBack, 125.94 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 518.3 }, { TEXT("release"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 114.16 },
		{ TEXT("tail"), TEXT("Pawn"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::DrawnSpeedSpread, 46.8 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::FirstBeliefError, 3.18 }, { TEXT("tail"), TEXT("Pawn"), 0, EMeasure::RestDistance, 3.13 },
		{ TEXT("tail"), TEXT("Pawn"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::DrawnSpeedSpread, 51.1 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::FirstBeliefError, 0.71 }, { TEXT("tail"), TEXT("Pawn"), 1, EMeasure::RestDistance, 0.61 },
	};

	/** SC-PWN-11: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn11[] = {
		{ TEXT("press"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.09 }, { TEXT("press"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 131.1 }, { TEXT("press"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 0.13 },
		{ TEXT("press"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 56.56 }, { TEXT("press"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 238.8 }, { TEXT("press"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 52.38 },
		{ TEXT("press"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 235.3 }, { TEXT("press"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("press"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.13 }, { TEXT("press"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 130.6 }, { TEXT("press"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 0.16 },
		{ TEXT("steady"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 249.9 }, { TEXT("steady"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 1.56 },
		{ TEXT("steady"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 250.1 }, { TEXT("steady"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 1.56 },
		{ TEXT("steady"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 249.3 }, { TEXT("steady"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 1.98 },
		{ TEXT("steady"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 249.3 }, { TEXT("steady"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 3.63 },
		{ TEXT("release"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 1.31 },
		{ TEXT("release"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 1.34 },
		{ TEXT("release"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 3.08 },
		{ TEXT("release"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 3.55 },
		{ TEXT("tail"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 0.14 }, { TEXT("tail"), TEXT("PawnA"), 0, EMeasure::RestDistance, 0.09 },
		{ TEXT("tail"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 0.27 }, { TEXT("tail"), TEXT("PawnB"), 0, EMeasure::RestDistance, 0.25 },
		{ TEXT("tail"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 2.74 }, { TEXT("tail"), TEXT("PawnA"), 1, EMeasure::RestDistance, 2.65 },
		{ TEXT("tail"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 3.34 }, { TEXT("tail"), TEXT("PawnB"), 1, EMeasure::RestDistance, 3.27 },
	};

	/** SC-PWN-11p: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn11p[] = {
		{ TEXT("press"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.09 }, { TEXT("press"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 131.1 }, { TEXT("press"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 0.13 },
		{ TEXT("press"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 51.32 }, { TEXT("press"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 227.7 }, { TEXT("press"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 47.66 },
		{ TEXT("press"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 224.6 }, { TEXT("press"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("press"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.13 }, { TEXT("press"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 130.6 }, { TEXT("press"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 0.16 },
		{ TEXT("steady"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 249.9 }, { TEXT("steady"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 1.56 },
		{ TEXT("steady"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 250.1 }, { TEXT("steady"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 1.56 },
		{ TEXT("steady"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 249.3 }, { TEXT("steady"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 1.98 },
		{ TEXT("steady"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("steady"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 }, { TEXT("steady"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 249.3 }, { TEXT("steady"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 3.63 },
		{ TEXT("release"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 1.31 },
		{ TEXT("release"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 1.34 },
		{ TEXT("release"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 3.08 },
		{ TEXT("release"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("release"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("release"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 3.55 },
		{ TEXT("tail"), TEXT("PawnA"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("PawnA"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("PawnA"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("PawnA"), 0, EMeasure::FirstBeliefError, 0.14 }, { TEXT("tail"), TEXT("PawnA"), 0, EMeasure::RestDistance, 0.09 },
		{ TEXT("tail"), TEXT("PawnB"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("PawnB"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("PawnB"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("PawnB"), 0, EMeasure::FirstBeliefError, 0.27 }, { TEXT("tail"), TEXT("PawnB"), 0, EMeasure::RestDistance, 0.25 },
		{ TEXT("tail"), TEXT("PawnA"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("PawnA"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("PawnA"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("PawnA"), 1, EMeasure::FirstBeliefError, 2.74 }, { TEXT("tail"), TEXT("PawnA"), 1, EMeasure::RestDistance, 2.65 },
		{ TEXT("tail"), TEXT("PawnB"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("PawnB"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("PawnB"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("PawnB"), 1, EMeasure::FirstBeliefError, 3.34 }, { TEXT("tail"), TEXT("PawnB"), 1, EMeasure::RestDistance, 3.27 },
	};

	/** SC-PWN-12: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn12[] = {
		{ TEXT("press"), TEXT("Player"), 0, EMeasure::HeadCorrection, 0.06 }, { TEXT("press"), TEXT("Player"), 0, EMeasure::PullBack, 0.06 }, { TEXT("press"), TEXT("Player"), 0, EMeasure::DrawnSpeedSpread, 130.8 }, { TEXT("press"), TEXT("Player"), 0, EMeasure::FirstBeliefError, 0.07 },
		{ TEXT("press"), TEXT("Bot"), 0, EMeasure::HeadCorrection, 70.94 }, { TEXT("press"), TEXT("Bot"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Bot"), 0, EMeasure::DrawnSpeedSpread, 300.6 }, { TEXT("press"), TEXT("Bot"), 0, EMeasure::FirstBeliefError, 67.39 },
		{ TEXT("press"), TEXT("Player"), 1, EMeasure::HeadCorrection, 56.58 }, { TEXT("press"), TEXT("Player"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Player"), 1, EMeasure::DrawnSpeedSpread, 235.3 }, { TEXT("press"), TEXT("Player"), 1, EMeasure::FirstBeliefError, 52.32 },
		{ TEXT("press"), TEXT("Bot"), 1, EMeasure::HeadCorrection, 42.22 }, { TEXT("press"), TEXT("Bot"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Bot"), 1, EMeasure::DrawnSpeedSpread, 205.1 }, { TEXT("press"), TEXT("Bot"), 1, EMeasure::FirstBeliefError, 44.30 },
		{ TEXT("steady"), TEXT("Player"), 0, EMeasure::HeadCorrection, 0.62 }, { TEXT("steady"), TEXT("Player"), 0, EMeasure::PullBack, 0.62 }, { TEXT("steady"), TEXT("Player"), 0, EMeasure::DrawnSpeedSpread, 262.6 }, { TEXT("steady"), TEXT("Player"), 0, EMeasure::FirstBeliefError, 0.55 },
		{ TEXT("steady"), TEXT("Bot"), 0, EMeasure::HeadCorrection, 109.53 }, { TEXT("steady"), TEXT("Bot"), 0, EMeasure::PullBack, 109.53 }, { TEXT("steady"), TEXT("Bot"), 0, EMeasure::DrawnSpeedSpread, 238.2 }, { TEXT("steady"), TEXT("Bot"), 0, EMeasure::FirstBeliefError, 113.98 },
		{ TEXT("steady"), TEXT("Player"), 1, EMeasure::HeadCorrection, 0.54 }, { TEXT("steady"), TEXT("Player"), 1, EMeasure::PullBack, 0.22 }, { TEXT("steady"), TEXT("Player"), 1, EMeasure::DrawnSpeedSpread, 263.3 }, { TEXT("steady"), TEXT("Player"), 1, EMeasure::FirstBeliefError, 0.46 },
		{ TEXT("steady"), TEXT("Bot"), 1, EMeasure::HeadCorrection, 94.61 }, { TEXT("steady"), TEXT("Bot"), 1, EMeasure::PullBack, 94.61 }, { TEXT("steady"), TEXT("Bot"), 1, EMeasure::DrawnSpeedSpread, 297.4 }, { TEXT("steady"), TEXT("Bot"), 1, EMeasure::FirstBeliefError, 95.67 },
		{ TEXT("release"), TEXT("Player"), 0, EMeasure::HeadCorrection, 0.13 }, { TEXT("release"), TEXT("Player"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Player"), 0, EMeasure::DrawnSpeedSpread, 289.5 }, { TEXT("release"), TEXT("Player"), 0, EMeasure::FirstBeliefError, 0.16 },
		{ TEXT("release"), TEXT("Bot"), 0, EMeasure::HeadCorrection, 67.70 }, { TEXT("release"), TEXT("Bot"), 0, EMeasure::PullBack, 67.70 }, { TEXT("release"), TEXT("Bot"), 0, EMeasure::DrawnSpeedSpread, 133.3 }, { TEXT("release"), TEXT("Bot"), 0, EMeasure::FirstBeliefError, 111.98 },
		{ TEXT("release"), TEXT("Player"), 1, EMeasure::HeadCorrection, 116.23 }, { TEXT("release"), TEXT("Player"), 1, EMeasure::PullBack, 116.23 }, { TEXT("release"), TEXT("Player"), 1, EMeasure::DrawnSpeedSpread, 494.1 }, { TEXT("release"), TEXT("Player"), 1, EMeasure::FirstBeliefError, 104.68 },
		{ TEXT("release"), TEXT("Bot"), 1, EMeasure::HeadCorrection, 110.01 }, { TEXT("release"), TEXT("Bot"), 1, EMeasure::PullBack, 110.01 }, { TEXT("release"), TEXT("Bot"), 1, EMeasure::DrawnSpeedSpread, 192.5 }, { TEXT("release"), TEXT("Bot"), 1, EMeasure::FirstBeliefError, 98.34 },
		{ TEXT("tail"), TEXT("Player"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Player"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Player"), 0, EMeasure::DrawnSpeedSpread, 72.1 }, { TEXT("tail"), TEXT("Player"), 0, EMeasure::FirstBeliefError, 0.26 }, { TEXT("tail"), TEXT("Player"), 0, EMeasure::RestDistance, 0.19 },
		{ TEXT("tail"), TEXT("Bot"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Bot"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Bot"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Bot"), 0, EMeasure::FirstBeliefError, 0.10 }, { TEXT("tail"), TEXT("Bot"), 0, EMeasure::RestDistance, 0.08 },
		{ TEXT("tail"), TEXT("Player"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Player"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Player"), 1, EMeasure::DrawnSpeedSpread, 77.1 }, { TEXT("tail"), TEXT("Player"), 1, EMeasure::FirstBeliefError, 0.31 }, { TEXT("tail"), TEXT("Player"), 1, EMeasure::RestDistance, 0.29 },
		{ TEXT("tail"), TEXT("Bot"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Bot"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Bot"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Bot"), 1, EMeasure::FirstBeliefError, 0.13 }, { TEXT("tail"), TEXT("Bot"), 1, EMeasure::RestDistance, 0.12 },
	};

	/** SC-PWN-12p: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn12p[] = {
		{ TEXT("press"), TEXT("Player"), 0, EMeasure::HeadCorrection, 0.06 }, { TEXT("press"), TEXT("Player"), 0, EMeasure::PullBack, 0.06 }, { TEXT("press"), TEXT("Player"), 0, EMeasure::DrawnSpeedSpread, 130.8 }, { TEXT("press"), TEXT("Player"), 0, EMeasure::FirstBeliefError, 0.07 },
		{ TEXT("press"), TEXT("Bot"), 0, EMeasure::HeadCorrection, 70.94 }, { TEXT("press"), TEXT("Bot"), 0, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Bot"), 0, EMeasure::DrawnSpeedSpread, 300.6 }, { TEXT("press"), TEXT("Bot"), 0, EMeasure::FirstBeliefError, 67.39 },
		{ TEXT("press"), TEXT("Player"), 1, EMeasure::HeadCorrection, 51.34 }, { TEXT("press"), TEXT("Player"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Player"), 1, EMeasure::DrawnSpeedSpread, 224.6 }, { TEXT("press"), TEXT("Player"), 1, EMeasure::FirstBeliefError, 47.60 },
		{ TEXT("press"), TEXT("Bot"), 1, EMeasure::HeadCorrection, 42.22 }, { TEXT("press"), TEXT("Bot"), 1, EMeasure::PullBack, 0.05 }, { TEXT("press"), TEXT("Bot"), 1, EMeasure::DrawnSpeedSpread, 205.1 }, { TEXT("press"), TEXT("Bot"), 1, EMeasure::FirstBeliefError, 44.30 },
		{ TEXT("steady"), TEXT("Player"), 0, EMeasure::HeadCorrection, 0.62 }, { TEXT("steady"), TEXT("Player"), 0, EMeasure::PullBack, 0.62 }, { TEXT("steady"), TEXT("Player"), 0, EMeasure::DrawnSpeedSpread, 262.6 }, { TEXT("steady"), TEXT("Player"), 0, EMeasure::FirstBeliefError, 0.55 },
		{ TEXT("steady"), TEXT("Bot"), 0, EMeasure::HeadCorrection, 109.53 }, { TEXT("steady"), TEXT("Bot"), 0, EMeasure::PullBack, 109.53 }, { TEXT("steady"), TEXT("Bot"), 0, EMeasure::DrawnSpeedSpread, 238.2 }, { TEXT("steady"), TEXT("Bot"), 0, EMeasure::FirstBeliefError, 113.98 },
		{ TEXT("steady"), TEXT("Player"), 1, EMeasure::HeadCorrection, 0.54 }, { TEXT("steady"), TEXT("Player"), 1, EMeasure::PullBack, 0.22 }, { TEXT("steady"), TEXT("Player"), 1, EMeasure::DrawnSpeedSpread, 263.3 }, { TEXT("steady"), TEXT("Player"), 1, EMeasure::FirstBeliefError, 0.46 },
		{ TEXT("steady"), TEXT("Bot"), 1, EMeasure::HeadCorrection, 94.61 }, { TEXT("steady"), TEXT("Bot"), 1, EMeasure::PullBack, 94.61 }, { TEXT("steady"), TEXT("Bot"), 1, EMeasure::DrawnSpeedSpread, 297.4 }, { TEXT("steady"), TEXT("Bot"), 1, EMeasure::FirstBeliefError, 95.67 },
		{ TEXT("release"), TEXT("Player"), 0, EMeasure::HeadCorrection, 0.13 }, { TEXT("release"), TEXT("Player"), 0, EMeasure::PullBack, 0.05 }, { TEXT("release"), TEXT("Player"), 0, EMeasure::DrawnSpeedSpread, 289.5 }, { TEXT("release"), TEXT("Player"), 0, EMeasure::FirstBeliefError, 0.16 },
		{ TEXT("release"), TEXT("Bot"), 0, EMeasure::HeadCorrection, 67.70 }, { TEXT("release"), TEXT("Bot"), 0, EMeasure::PullBack, 67.70 }, { TEXT("release"), TEXT("Bot"), 0, EMeasure::DrawnSpeedSpread, 133.3 }, { TEXT("release"), TEXT("Bot"), 0, EMeasure::FirstBeliefError, 111.98 },
		{ TEXT("release"), TEXT("Player"), 1, EMeasure::HeadCorrection, 116.23 }, { TEXT("release"), TEXT("Player"), 1, EMeasure::PullBack, 116.23 }, { TEXT("release"), TEXT("Player"), 1, EMeasure::DrawnSpeedSpread, 494.1 }, { TEXT("release"), TEXT("Player"), 1, EMeasure::FirstBeliefError, 104.68 },
		{ TEXT("release"), TEXT("Bot"), 1, EMeasure::HeadCorrection, 110.01 }, { TEXT("release"), TEXT("Bot"), 1, EMeasure::PullBack, 110.01 }, { TEXT("release"), TEXT("Bot"), 1, EMeasure::DrawnSpeedSpread, 192.5 }, { TEXT("release"), TEXT("Bot"), 1, EMeasure::FirstBeliefError, 98.34 },
		{ TEXT("tail"), TEXT("Player"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Player"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Player"), 0, EMeasure::DrawnSpeedSpread, 72.1 }, { TEXT("tail"), TEXT("Player"), 0, EMeasure::FirstBeliefError, 0.26 }, { TEXT("tail"), TEXT("Player"), 0, EMeasure::RestDistance, 0.19 },
		{ TEXT("tail"), TEXT("Bot"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Bot"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Bot"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Bot"), 0, EMeasure::FirstBeliefError, 0.10 }, { TEXT("tail"), TEXT("Bot"), 0, EMeasure::RestDistance, 0.08 },
		{ TEXT("tail"), TEXT("Player"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Player"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Player"), 1, EMeasure::DrawnSpeedSpread, 77.1 }, { TEXT("tail"), TEXT("Player"), 1, EMeasure::FirstBeliefError, 0.31 }, { TEXT("tail"), TEXT("Player"), 1, EMeasure::RestDistance, 0.29 },
		{ TEXT("tail"), TEXT("Bot"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Bot"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Bot"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Bot"), 1, EMeasure::FirstBeliefError, 0.13 }, { TEXT("tail"), TEXT("Bot"), 1, EMeasure::RestDistance, 0.12 },
	};

	/** SC-PWN-13a: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn13a[] = {
		{ TEXT("ride"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 24.87 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::PullBack, 21.90 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 110.0 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 53.96 },
		{ TEXT("ride"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 79.3 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 85.36 },
		{ TEXT("ride"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 24.87 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::PullBack, 21.90 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 109.5 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 53.96 },
		{ TEXT("ride"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 77.9 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 85.36 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 20.78 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 20.57 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 37.2 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 49.22 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 4.80 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 6.7 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 24.00 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 20.78 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 20.57 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 36.8 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 49.22 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 4.80 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 6.2 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 24.00 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-13ap: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn13ap[] = {
		{ TEXT("ride"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 24.87 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::PullBack, 21.90 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 110.0 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 53.96 },
		{ TEXT("ride"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 79.3 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 85.36 },
		{ TEXT("ride"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 24.87 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::PullBack, 21.90 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 109.5 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 53.96 },
		{ TEXT("ride"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 77.9 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 85.36 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 20.78 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 20.57 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 37.2 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 49.22 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 4.80 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 6.7 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 24.00 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 20.78 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 20.57 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 36.8 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 49.22 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 4.80 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 6.2 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 24.00 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-13b: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn13b[] = {
		{ TEXT("ride"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 21.84 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::PullBack, 20.34 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 96.7 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 47.20 },
		{ TEXT("ride"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 76.9 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 69.89 },
		{ TEXT("ride"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 21.85 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::PullBack, 20.22 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 96.5 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 47.23 },
		{ TEXT("ride"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 77.0 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 69.92 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 18.59 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 31.4 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 39.93 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 5.13 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 16.30 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 18.60 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 31.2 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 39.95 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 5.15 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 16.31 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-13bp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn13bp[] = {
		{ TEXT("ride"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 21.84 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::PullBack, 20.34 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 96.7 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 47.20 },
		{ TEXT("ride"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 76.9 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 69.89 },
		{ TEXT("ride"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 21.85 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::PullBack, 20.22 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 96.5 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 47.23 },
		{ TEXT("ride"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 77.0 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 69.92 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 18.59 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 31.4 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 39.93 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 5.13 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 16.30 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 18.60 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 31.2 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 39.95 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 5.15 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 16.31 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-13c: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn13c[] = {
		{ TEXT("ride"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 39.17 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::PullBack, 39.15 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 60.5 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 78.87 },
		{ TEXT("ride"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 79.0 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 85.36 },
		{ TEXT("ride"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 39.17 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::PullBack, 39.15 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 59.3 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 78.87 },
		{ TEXT("ride"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 77.4 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 85.36 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 19.12 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 19.11 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 42.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 51.36 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 1.07 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 19.50 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 19.12 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 19.11 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 42.4 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 51.36 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 1.07 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 19.50 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** SC-PWN-13cp: 1.5 times what the first clean run measured, at least 0.05 cm or 5 cm/s. */
	static const FNetPhysScenarioCeiling ScPwn13cp[] = {
		{ TEXT("ride"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 39.17 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::PullBack, 39.15 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 60.5 }, { TEXT("ride"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 78.87 },
		{ TEXT("ride"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 79.0 }, { TEXT("ride"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 85.36 },
		{ TEXT("ride"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 39.17 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::PullBack, 39.15 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 59.3 }, { TEXT("ride"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 78.87 },
		{ TEXT("ride"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 77.4 }, { TEXT("ride"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 85.36 },
		{ TEXT("tail"), TEXT("Rider"), 0, EMeasure::HeadCorrection, 19.12 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::PullBack, 19.11 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::DrawnSpeedSpread, 42.0 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::FirstBeliefError, 51.36 }, { TEXT("tail"), TEXT("Rider"), 0, EMeasure::RestDistance, 1.07 },
		{ TEXT("tail"), TEXT("Platform"), 0, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::FirstBeliefError, 19.50 }, { TEXT("tail"), TEXT("Platform"), 0, EMeasure::RestDistance, 0.05 },
		{ TEXT("tail"), TEXT("Rider"), 1, EMeasure::HeadCorrection, 19.12 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::PullBack, 19.11 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::DrawnSpeedSpread, 42.4 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::FirstBeliefError, 51.36 }, { TEXT("tail"), TEXT("Rider"), 1, EMeasure::RestDistance, 1.07 },
		{ TEXT("tail"), TEXT("Platform"), 1, EMeasure::HeadCorrection, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::PullBack, 0.05 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::DrawnSpeedSpread, 5.0 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::FirstBeliefError, 19.50 }, { TEXT("tail"), TEXT("Platform"), 1, EMeasure::RestDistance, 0.05 },
	};

	/** No rows for a case that has no table. */
	inline TConstArrayView<FNetPhysScenarioCeiling> Find(const TCHAR* CaseId)
	{
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-01")) == 0)
		{
			return ScPwn01;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-01b")) == 0)
		{
			return ScPwn01b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-01bp")) == 0)
		{
			return ScPwn01bp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-01c")) == 0)
		{
			return ScPwn01c;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-01cp")) == 0)
		{
			return ScPwn01cp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-01p")) == 0)
		{
			return ScPwn01p;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-02")) == 0)
		{
			return ScPwn02;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-02p")) == 0)
		{
			return ScPwn02p;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-03")) == 0)
		{
			return ScPwn03;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-03p")) == 0)
		{
			return ScPwn03p;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-04a")) == 0)
		{
			return ScPwn04a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-04ap")) == 0)
		{
			return ScPwn04ap;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-04b")) == 0)
		{
			return ScPwn04b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-04bp")) == 0)
		{
			return ScPwn04bp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-04c")) == 0)
		{
			return ScPwn04c;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-04cp")) == 0)
		{
			return ScPwn04cp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-05a")) == 0)
		{
			return ScPwn05a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-05ap")) == 0)
		{
			return ScPwn05ap;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-05b")) == 0)
		{
			return ScPwn05b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-05bp")) == 0)
		{
			return ScPwn05bp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-05c")) == 0)
		{
			return ScPwn05c;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-05cp")) == 0)
		{
			return ScPwn05cp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-06")) == 0)
		{
			return ScPwn06;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-06p")) == 0)
		{
			return ScPwn06p;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-07a")) == 0)
		{
			return ScPwn07a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-07ap")) == 0)
		{
			return ScPwn07ap;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-07b")) == 0)
		{
			return ScPwn07b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-07bp")) == 0)
		{
			return ScPwn07bp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-08a")) == 0)
		{
			return ScPwn08a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-08ap")) == 0)
		{
			return ScPwn08ap;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-08b")) == 0)
		{
			return ScPwn08b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-08bp")) == 0)
		{
			return ScPwn08bp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-08c")) == 0)
		{
			return ScPwn08c;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-08cp")) == 0)
		{
			return ScPwn08cp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-09a")) == 0)
		{
			return ScPwn09a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-09ap")) == 0)
		{
			return ScPwn09ap;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-09b")) == 0)
		{
			return ScPwn09b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-09bp")) == 0)
		{
			return ScPwn09bp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-09c")) == 0)
		{
			return ScPwn09c;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-09cp")) == 0)
		{
			return ScPwn09cp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-10a")) == 0)
		{
			return ScPwn10a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-10ap")) == 0)
		{
			return ScPwn10ap;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-10b")) == 0)
		{
			return ScPwn10b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-10bp")) == 0)
		{
			return ScPwn10bp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-10c")) == 0)
		{
			return ScPwn10c;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-10cp")) == 0)
		{
			return ScPwn10cp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-11")) == 0)
		{
			return ScPwn11;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-11p")) == 0)
		{
			return ScPwn11p;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-12")) == 0)
		{
			return ScPwn12;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-12p")) == 0)
		{
			return ScPwn12p;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-13a")) == 0)
		{
			return ScPwn13a;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-13ap")) == 0)
		{
			return ScPwn13ap;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-13b")) == 0)
		{
			return ScPwn13b;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-13bp")) == 0)
		{
			return ScPwn13bp;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-13c")) == 0)
		{
			return ScPwn13c;
		}
		if (FCString::Strcmp(CaseId, TEXT("SC-PWN-13cp")) == 0)
		{
			return ScPwn13cp;
		}
		return TConstArrayView<FNetPhysScenarioCeiling>();
	}
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
