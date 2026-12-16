// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if !UE_BUILD_SHIPPING

#include "Containers/ArrayView.h"
#include "Delegates/Delegate.h"
#include "VersePredictsContext.h"
#include "VersePredictsTypes.h"

class APlayerController;
class UWorld;

#define UE_API VERSEPREDICTS_API

/**
 * Replication events an automated test can observe.
 */
namespace VersePredictsTest
{
	struct FPayloadApplied
	{
		/**
		 * Objects that took a field write.
		 * Empty for a payload carrying nothing but function cells.
		 * Valid only for the duration of the broadcast.
		 */
		TArrayView<const FVersePredictsID> AppliedObjects;

		/**
		 * Over the reliable RPC: the count of payloads with a main chunk applied so far.
		 * Over the data streams: for a field-lane apply, the newest field-lane serial the object's state is whole at;
		 * for a definitions payload, the field-lane serial it was built at, 0 when it carries nothing.
		 * Either way in the index space ServerOnPayloadBuilt reports for the same client.
		 */
		int32 PayloadIndex = 0;

		/** The client world that applied the payload. Several clients can share a process, and every listener hears every client's applies. */
		const UWorld* World = nullptr;

		/** The client node that applied the payload, for calls that take one, such as ClientNumPredictsFuncsInContext. */
		FVersePredictsNode Node;
	};

	/**
	 * Fires on a client at the end of every replication apply, whether or not a field was written.
	 * Over the data streams it also fires for each object whose field-lane values were applied, once none of its older values still waits for a reference.
	 */
	using FClientOnPayloadApplied = TMulticastDelegate<void(const FPayloadApplied&)>;
	UE_API extern FClientOnPayloadApplied ClientOnPayloadApplied;

	/**
	 * Fires on the server for each payload with a main chunk built for a reliable-RPC client, before it goes out.
	 * For a data-stream client it fires instead at the start of each replication pass that builds payloads, with the lowest field-lane serial a value captured
	 * from then on can carry.
	 * A test waiting for a write takes the first index after the write, minus one, as its baseline: an apply above it comes from a pass that began after the write.
	 * With Verse.Predicts.FieldLane.CoalesceFrames on, an object that pass does not harvest can still send older values under a higher serial.
	 */
	using FServerOnPayloadBuilt = TMulticastDelegate<void(APlayerController* /*Client*/, int32 /*PayloadIndex*/)>;
	UE_API extern FServerOnPayloadBuilt ServerOnPayloadBuilt;
}

#undef UE_API

#endif // !UE_BUILD_SHIPPING
