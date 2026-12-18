// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Engine/EngineTypes.h"

/**
 * What the input and state flow cases read of a pawn beyond its callback rows: the marks its data callbacks leave on an input,
 * the settings its settings component carries, one entry of a history, and the counters of its network physics component.
 */

/** What the merge, interpolation and decay callbacks did to an input before the component applied it. */
struct FNetPhysPawnDataMarks
{
	/** MergeData calls that went into the data, those of the merged-in data included. */
	int32 NumMerged = 0;
	/** 1 when the data is the result of an InterpolateData call. */
	int32 NumInterpolated = 0;
	/** The amount of the last DecayData call on the data; negative without one. */
	float DecayAmount = -1.0f;
};

/** Per-pawn network physics settings: what the data asset of the pawn's settings component holds on every machine. A toggle left off leaves the console value in force. */
struct FNetPhysPawnSettings
{
	/** False: the pawn has the settings component and the component has no data asset. */
	bool bHasAsset = true;
	bool bOverrideRedundantInputs = false;
	int32 RedundantInputs = 2;
	bool bOverrideRedundantRemoteInputs = false;
	int32 RedundantRemoteInputs = 1;
	bool bOverrideRedundantStates = false;
	int32 RedundantStates = 0;
	bool bOverrideCompareState = false;
	bool bCompareState = false;
	bool bOverrideCompareStateIncludeSimProxies = false;
	bool bCompareStateIncludeSimProxies = false;
	bool bOverrideCompareInput = false;
	bool bCompareInput = false;
	bool bOverrideSimProxyRepMode = false;
	EPhysicsReplicationMode SimProxyRepMode = EPhysicsReplicationMode::PredictiveInterpolation;
};

/** One entry of a pawn's input or state history as the physics thread half holds it, read between steps. */
struct FNetPhysPawnHistoryEntry
{
	/** The history holds an entry of exactly the frame asked for. */
	bool bIsValid = false;
	/** As a callback row has them: bit 0 received, bit 1 altered, bit 2 important. */
	uint8 Flags = 0;
	/** The move input along X of an input, the charge of a state. */
	float Value = 0.0f;
	/** The server frame the entry is stamped with. */
	int32 DataServerFrame = INDEX_NONE;
};

/** Counters of a pawn's network physics component in one world, read between steps. Frames are server frames; INDEX_NONE where there is none. */
struct FNetPhysPawnFlowStatus
{
	/** How many inputs the owner sends per message, as the replicated property holds it in that world. */
	int32 InputsToNetworkOwner = INDEX_NONE;
	int32 InputHistorySize = 0;
	int32 StateHistorySize = 0;
	/** The newest frame the input history of the physics thread half holds. */
	int32 InputHistoryLatestServerFrame = INDEX_NONE;
	int32 StateHistoryLatestServerFrame = INDEX_NONE;
	/** What the component answers when asked for its latest received state frame. */
	int32 LatestReceivedStateServerFrame = INDEX_NONE;
	/** The newest replication target the rewind data of that world holds for the pawn's body. */
	int32 RewindTargetServerFrame = INDEX_NONE;
};
