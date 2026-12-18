// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreTypes.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "NetPhysUnitIriTypes.generated.h"

/** The reflected payload and action types the Unit.Serialize.Iris cases send through the collection serializers. */

/** A data payload with two reflected fields and one plain member. */
USTRUCT()
struct FNetPhysUnitIriPayloadA : public FNetworkPhysicsPayload
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Counter = 0;

	UPROPERTY()
	float Axis = 0.0f;

	int32 PlainMember = 0;
};

/** A second data payload type with the reflected layout of A. */
USTRUCT()
struct FNetPhysUnitIriPayloadB : public FNetworkPhysicsPayload
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Counter = 0;

	UPROPERTY()
	float Axis = 0.0f;
};

/** A data payload type no case quantizes, so a receiver knows its hash only from the scan of loaded structs. */
USTRUCT()
struct FNetPhysUnitIriPayloadNeverSent : public FNetworkPhysicsPayload
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Counter = 0;
};

/** An action with one reflected field and one plain member. */
USTRUCT()
struct FNetPhysUnitIriActionA : public FNetworkPhysicsActionPayload
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Amount = 0;

	int32 PlainMember = 0;
};

/** A second action type with another reflected layout. */
USTRUCT()
struct FNetPhysUnitIriActionB : public FNetworkPhysicsActionPayload
{
	GENERATED_BODY()

	UPROPERTY()
	float Strength = 0.0f;
};

/** A reflected struct that derives from neither payload base. */
USTRUCT()
struct FNetPhysUnitIriNotAPayload
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;
};
