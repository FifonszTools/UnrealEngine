// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerbToolsetDelivery.h"

#include "VerbFilter.h"
#include "VerbMessages/VerbMessageBase.h"
#include "VerbToolsetStructArgs.h"

namespace UE::VerbToolset
{
	void DescribeListener(const TSharedStruct<FVerbListenerBase>& Listener, FString& OutKind, FString& OutMessageType, FString& OutFilterType)
	{
		OutKind.Reset();
		OutMessageType.Reset();
		OutFilterType.Reset();
		if (!Listener.IsValid())
		{
			OutKind = TEXT("(invalid)");
			return;
		}

		OutKind = GetNameSafe(Listener.GetScriptStruct());
		const FVerbListenerBase& Base = Listener.Get();
		if (!Base.IsValid())
		{
			// The dispatch skips it and never touches its filter view, which may point at freed memory: kind only.
			return;
		}
		if (const UScriptStruct* MessageType = Base.GetListenedMessageType())
		{
			OutMessageType = MessageType->GetPathName();
		}
		const FConstStructView Filter = Base.GetListenedFilter();
		if (Filter.IsValid())
		{
			OutFilterType = Filter.GetScriptStruct()->GetPathName();
		}
	}

	bool IsReproducibleListener(const FVerbListenerBase& Listener)
	{
		return Listener.GetListenedMessageType() != nullptr || Listener.GetListenedFilter().IsValid();
	}

	bool ParticipantsContainAuthor(const TSet<TObjectPtr<UObject>>& Participants, UObject* Author, const FObjectKey& AuthorObjectKey)
	{
		if (Author)
		{
			return Participants.Contains(Author);
		}

		for (const TObjectPtr<UObject>& Participant : Participants)
		{
			if (Participant && FObjectKey(Participant.Get()) == AuthorObjectKey)
			{
				return true;
			}
		}
		return false;
	}

	FDeliveryCheck CheckDelivery(const TSharedStruct<FVerbListenerBase>* Listener, const FDeliveryInputs& Inputs)
	{
		FDeliveryCheck Check;

		// The dispatch loop skips an invalid shared struct or a listener whose IsValid() fails.
		if (!Listener)
		{
			Check.Verdict = EVerbDeliveryVerdict::ListenerInvalid;
			Check.Reason = TEXT("The listener is no longer registered.");
			return Check;
		}
		if (!Listener->IsValid() || !Listener->Get().IsValid())
		{
			Check.Verdict = EVerbDeliveryVerdict::ListenerInvalid;
			Check.Reason = TEXT("The listener is invalid: its handle is gone, or its filter or callback is unset.");
			return Check;
		}
		Check.bListenerValid = true;

		const FVerbListenerBase& Base = Listener->Get();
		if (!IsReproducibleListener(Base))
		{
			Check.AuthorIsParticipant = EVerbCheck::NotEvaluated;
			Check.TypeMatch = EVerbCheck::NotEvaluated;
			Check.FilterPass = EVerbCheck::NotEvaluated;
			Check.Verdict = EVerbDeliveryVerdict::NotReproducible;
			Check.Reason = FString::Printf(TEXT("%s exposes neither a message type nor a filter struct (for example a bridge module listener, or a custom native listener), so a read tool cannot reproduce its decision."),
				*GetNameSafe(Listener->GetScriptStruct()));
			return Check;
		}

		// A message with a resolver: the resolution is not known, because running a resolver may have side effects.
		if (Inputs.bResolverNotRun)
		{
			const bool bAuthorIsParticipant = ParticipantsContainAuthor(Base.GetParticipants(), Inputs.Author, Inputs.AuthorObjectKey);
			Check.AuthorIsParticipant = bAuthorIsParticipant ? EVerbCheck::Pass : EVerbCheck::Fail;
			Check.TypeMatch = EVerbCheck::NotEvaluated;
			Check.FilterPass = EVerbCheck::NotEvaluated;
			Check.Verdict = EVerbDeliveryVerdict::NotReproducible;
			Check.Reason = TEXT("The message has a resolver. The tools never run resolvers, so the message native listeners received is unknown.");
			return Check;
		}

		// FNativeVerbListenerBase::ProcessMessage: native resolution first.
		if (!Inputs.bNativeDispatch || !Inputs.ResolvedMessage.IsValid())
		{
			Check.Verdict = EVerbDeliveryVerdict::NoNativeDispatch;
			Check.Reason = TEXT("The message does not reach native listeners (SupportNativeListeners is false).");
			return Check;
		}

		// Then the exact author among the participants.
		const bool bAuthorIsParticipant = ParticipantsContainAuthor(Base.GetParticipants(), Inputs.Author, Inputs.AuthorObjectKey);
		Check.AuthorIsParticipant = bAuthorIsParticipant ? EVerbCheck::Pass : EVerbCheck::Fail;
		if (!bAuthorIsParticipant)
		{
			Check.Verdict = EVerbDeliveryVerdict::AuthorNotParticipant;
			Check.Reason = TEXT("The author is not among the listener's participants. Native listeners match the exact author, not its participant key.");
			return Check;
		}

		const TConstStructView<FVerbMessageBase> Message = MakeConstStructView<FVerbMessageBase>(Inputs.ResolvedMessage.GetScriptStruct(), Inputs.ResolvedMessage.GetMemory());

		// Type listener: IsChildOf the listened type.
		if (const UScriptStruct* ListenedType = Base.GetListenedMessageType())
		{
			const bool bTypeMatches = Message.GetScriptStruct()->IsChildOf(ListenedType);
			Check.TypeMatch = bTypeMatches ? EVerbCheck::Pass : EVerbCheck::Fail;
			Check.Verdict = bTypeMatches ? EVerbDeliveryVerdict::Delivered : EVerbDeliveryVerdict::TypeMismatch;
			Check.Reason = bTypeMatches
				? FString::Printf(TEXT("%s is a %s."), *Message.GetScriptStruct()->GetName(), *ListenedType->GetName())
				: FString::Printf(TEXT("%s is not a child of %s."), *Message.GetScriptStruct()->GetName(), *ListenedType->GetName());
			return Check;
		}

		// Filter listener: Evaluate, then GetDelta. The filter does its own type check.
		const FConstStructView FilterView = Base.GetListenedFilter();
		if (!Inputs.bEvaluateFilter)
		{
			Check.FilterPass = EVerbCheck::NotEvaluated;
			Check.Verdict = EVerbDeliveryVerdict::NotReproducible;
			Check.Reason = TEXT("A garbage collection ran since the broadcast, so the stored message copy is not safe to evaluate. Set VerbToolset.ExplainAtBroadcast 1 to record verdicts at broadcast.");
			return Check;
		}

		const FVerbFilter& Filter = MakeConstStructView<FVerbFilter>(FilterView.GetScriptStruct(), FilterView.GetMemory()).Get();
		const bool bPassed = Filter.Evaluate(Message);
		Check.FilterPass = bPassed ? EVerbCheck::Pass : EVerbCheck::Fail;
		if (!bPassed)
		{
			Check.Verdict = EVerbDeliveryVerdict::FilterRejected;
			Check.Reason = FString::Printf(TEXT("%s rejected the message (filter values as they are now)."), *FilterView.GetScriptStruct()->GetName());
			return Check;
		}
		Check.FilterDelta = Filter.GetDelta(Message);
		Check.Verdict = EVerbDeliveryVerdict::Delivered;
		Check.Reason = FString::Printf(TEXT("%s passed with delta %g."), *FilterView.GetScriptStruct()->GetName(), Check.FilterDelta);
		return Check;
	}
}
