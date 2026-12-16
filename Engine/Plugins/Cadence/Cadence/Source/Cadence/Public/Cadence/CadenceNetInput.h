// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "InputTriggers.h"
#include "Math/NumericLimits.h"
#include "Math/Vector.h"
#include "Net/Serialization/FastArraySerializer.h"
#include "UObject/Class.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"

#include "CadenceNetInput.generated.h"

class FArchive;
class UInputAction;
class UPackageMap;

/** One input entry as it crosses the wire; the owning action travels once per window, not per entry. */
USTRUCT()
struct FCadenceNetInputEntry
{
	GENERATED_BODY()

	UPROPERTY()
	uint32 Frame = 0;

	UPROPERTY()
	FVector Value = FVector::ZeroVector;

	/** EInputActionValueType as a byte (Bool / Axis1D / Axis2D / Axis3D). */
	UPROPERTY()
	uint8 ValueType = 0;

	/** Bitmask of every event the frame dispatches: carries ETriggerEvent mask deliberately not ETriggerEventInternal because that enum's numeric order is firing priority and free to change, unsuitable for wire format. */
	UPROPERTY()
	uint8 TriggerEventMask = 0;

	UPROPERTY()
	float ElapsedProcessedTime = 0.0f;

	UPROPERTY()
	float ElapsedTriggeredTime = 0.0f;

	/** Sub-step input only: FCadenceInputEntry::SubStepFraction in 1/256ths of a step. */
	UPROPERTY()
	uint8 SubStepFraction = 0;

	/** Sub-step input only: FCadenceInputEntry::SubStepParts, fractions in 1/256ths, values in the window's value type. */
	UPROPERTY()
	TArray<uint8> SubStepPartFractions;

	UPROPERTY()
	TArray<FVector> SubStepPartValues;
};

/** One action's redundant window inside an input batch. */
USTRUCT()
struct FCadenceNetInputActionWindow
{
	GENERATED_BODY()

	/** Null after receive when the window was sent by subscription ID; resolve SubscriptionId with the receiving manager. */
	UPROPERTY()
	TObjectPtr<const UInputAction> Action = nullptr;

	/** FCadenceInputSubscription::ReplicationID of Action in the subscription array of the connection the batch crosses, or INDEX_NONE to send the object reference. The sender fills it per connection: IDs are per array, not global. */
	int32 SubscriptionId = INDEX_NONE;

	/** Strictly ascending frames, all of the action's value type. */
	UPROPERTY()
	TArray<FCadenceNetInputEntry> Entries;
};

/**
 * Every action window of one input source for one send, as one RPC parameter.
 *
 * Values and elapsed times arrive bit-identical to what the sender stored (except -0, which arrives as +0), so the server
 * applies what the client predicted with; the value is first converted to the action asset's value type, as the
 * receiver sanitises it. At most UE::Cadence::MaxInputEntriesPerBatch entries in total. Wire format, per window:
 * - 1 bit bySubscriptionId, then the subscription ID (packed) or the UInputAction object reference
 * - value type (2 bits), entry count (packed), first frame (packed)
 * - per entry after the first: 1 bit "next frame", else the frame delta (packed); 1 bit "same level as the previous
 *   entry" (trigger mask and value), else the mask (5 bits) and the value
 * - value: Boolean 1 bit; each axis component used by the type is 1 bit zero, else 1 bit float-exact and a float or a
 *   double
 * - each elapsed time: 2 bits zero / previous plus previous step / raw float; a held action costs 4 bits per frame
 */
USTRUCT()
struct FCadenceNetInputBatch
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FCadenceNetInputActionWindow> Windows;

	CADENCE_API bool NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess);

	/** Whether the wire format can carry this batch and a receiver would accept it: window, entry and frame-order limits. */
	CADENCE_API bool IsWithinWireLimits() const;

	/** Sender: make the batch fit the wire limits, dropping windows past the action cap, entries whose frame does not rise, and each window's oldest entries past the per-window and then the batch entry cap. */
	CADENCE_API void TrimToWireLimits();

	CADENCE_API int32 NumEntries() const;

	/** A worst-case bit count of the batch as NetSerialize writes it, which the sender keeps under Iris's ceiling. */
	CADENCE_API uint32 EstimateWireBits() const;
};

template<>
struct TStructOpsTypeTraits<FCadenceNetInputBatch> : public TStructOpsTypeTraitsBase2<FCadenceNetInputBatch>
{
	enum
	{
		WithNetSerializer = true,
	};
};

/** One action the server applies, and the trigger events it wants for it. */
USTRUCT()
struct FCadenceInputSubscription final : public FFastArraySerializerItem
{
	GENERATED_BODY()

	UPROPERTY()
	TObjectPtr<const UInputAction> Action = nullptr;

	/** ETriggerEvent bitmask. */
	UPROPERTY()
	uint8 TriggerEventMask = 0;

	/** Server only, world real time: when this item was added. Not replicated, so 0 on a client. */
	double AddedTimeSeconds = 0.0;
};

/**
 * The input actions the server applies, replicated to each connection's ACadenceClientManager.
 *
 * Both directions name a subscribed action by its ReplicationID instead of an object reference, and a client sends
 * only subscribed actions (cadence.Input.FilterBySubscription), so input nothing on the server consumes never crosses
 * the wire. The server does not enforce it: a window sent by object reference is still accepted, bounded by
 * UE::Cadence::MaxInputActionsPerSource. Entries are only added, so an ID stays valid for the connection's lifetime.
 */
USTRUCT()
struct FCadenceInputSubscriptionArray final : public FFastArraySerializer
{
	GENERATED_BODY()

	bool NetDeltaSerialize(FNetDeltaSerializeInfo& DeltaParms)
	{
		return FFastArraySerializer::FastArrayDeltaSerialize<FCadenceInputSubscription, FCadenceInputSubscriptionArray>(Entries, DeltaParms, *this);
	}

	/** Server: subscribe Action, or widen its mask. Returns true when the array changed. */
	CADENCE_API bool AddSubscription(const UInputAction* Action, ETriggerEvent TriggerEventMask, double NowSeconds);

	/** The subscribed trigger events of Action, or None. */
	CADENCE_API ETriggerEvent GetSubscribedEvents(const UInputAction* Action) const;

	/** ReplicationID of Action's entry, or INDEX_NONE when it has none or (server) was added after NotAddedAfterSeconds; the same on the server and the owning client. */
	CADENCE_API int32 FindReplicationId(const UInputAction* Action, double NotAddedAfterSeconds = TNumericLimits<double>::Max()) const;

	CADENCE_API const UInputAction* FindActionByReplicationId(int32 ReplicationId) const;

	int32 Num() const
	{
		return Entries.Num();
	}

private:
	const FCadenceInputSubscription* FindEntry(const UInputAction* Action) const;

	UPROPERTY()
	TArray<FCadenceInputSubscription> Entries;
};

template<>
struct TStructOpsTypeTraits<FCadenceInputSubscriptionArray> : public TStructOpsTypeTraitsBase2<FCadenceInputSubscriptionArray>
{
	enum
	{
		WithNetDeltaSerializer = true,
	};
};

/** Per-world input replication counters (cadence.Input.DumpState). Entries count frames of one action. */
struct FCadenceInputNetStats
{
	/** Client -> server. */
	uint64 BatchesSent = 0;
	uint64 WindowsSent = 0;
	uint64 EntriesSent = 0;
	uint64 WindowsSentById = 0;
	/** Captured actions the client did not send because the server does not subscribe to them. */
	uint64 WindowsFilteredUnsubscribed = 0;

	/** Server: client -> server receive. */
	uint64 BatchesReceived = 0;
	uint64 EntriesReceived = 0;
	uint64 WindowsRejectedUnknownId = 0;
	uint64 EntriesRejectedStamp = 0;
	uint64 EntriesRejectedSanitize = 0;

	/** Server: steps the connections' tick offset buffers grew and shrank by (cadence.TickOffset.DynamicBuffer). */
	uint64 TickOffsetBufferGrows = 0;
	uint64 TickOffsetBufferShrinks = 0;

	/** Server -> clients (counted once per connection sent to). */
	uint64 FanOutBatchesSent = 0;
	uint64 FanOutEntriesSent = 0;

	/** Client: server -> client receive. */
	uint64 FanOutBatchesReceived = 0;
	uint64 FanOutEntriesReceived = 0;

	CADENCE_API FString ToString() const;
};
