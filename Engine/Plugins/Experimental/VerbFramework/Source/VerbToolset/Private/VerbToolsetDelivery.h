// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "StructUtils/StructView.h"
#include "UObject/ObjectKey.h"
#include "VerbToolsetTypes.h"
#include "VerbTypes.h"

namespace UE::VerbToolset
{
	/** Outcome of mirroring one listener's native dispatch, without calling its callback. */
	struct FDeliveryCheck
	{
		bool bListenerValid = false;
		EVerbCheck AuthorIsParticipant = EVerbCheck::NotApplicable;
		EVerbCheck TypeMatch = EVerbCheck::NotApplicable;
		EVerbCheck FilterPass = EVerbCheck::NotApplicable;
		double FilterDelta = 0.0;
		EVerbDeliveryVerdict Verdict = EVerbDeliveryVerdict::NotReproducible;
		FString Reason;
	};

	/** Inputs of one broadcast as the dispatch saw them. */
	struct FDeliveryInputs
	{
		/** Author after redirection; null when the author is gone. */
		UObject* Author = nullptr;

		/** Identity of the author, used when Author is null. */
		FObjectKey AuthorObjectKey;

		/** False when the message cannot reach native listeners. */
		bool bNativeDispatch = false;

		/** The resolved native message; may be invalid when bNativeDispatch is false. */
		FConstStructView ResolvedMessage;

		/** True for a message with a resolver: the tools never run one, so what native listeners received is unknown. */
		bool bResolverNotRun = false;

		/** False when the filter must not run (a GC may have changed what the message copy points to). */
		bool bEvaluateFilter = true;
	};

	/** Kind, message type and filter type of a listener, as the tools report them. */
	void DescribeListener(const TSharedStruct<FVerbListenerBase>& Listener, FString& OutKind, FString& OutMessageType, FString& OutFilterType);

	/** True for listeners the mirror can reproduce: the native listeners, which expose a message type or a filter. */
	bool IsReproducibleListener(const FVerbListenerBase& Listener);

	/**
	 * Mirrors FNativeVerbListenerBase::ProcessMessage and its two native listener kinds for one listener: validity, native
	 * dispatch, exact author among the participants, then the type check or the filter's Evaluate and GetDelta. Runs no
	 * callback and no bridge module code. Listener may be null (unregistered since the broadcast).
	 */
	FDeliveryCheck CheckDelivery(const TSharedStruct<FVerbListenerBase>* Listener, const FDeliveryInputs& Inputs);

	/** True if Participants holds Author (or, when Author is null, an object with AuthorObjectKey). */
	bool ParticipantsContainAuthor(const TSet<TObjectPtr<UObject>>& Participants, UObject* Author, const FObjectKey& AuthorObjectKey);
}
