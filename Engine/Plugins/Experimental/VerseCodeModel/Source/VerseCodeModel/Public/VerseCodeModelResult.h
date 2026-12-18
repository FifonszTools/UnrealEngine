// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Requires.h"
#include "Templates/SharedPointer.h"

#include <type_traits>

#define UE_API VERSECODEMODEL_API

/** What a call the model may refuse answers: whether it was done, and why not when it was not. */
struct FVerseCodeModelResult
{
	bool bOk = false;

	/** Why the call was refused; empty when bOk. */
	FText Reason;

	static FVerseCodeModelResult Ok()
	{
		FVerseCodeModelResult Result;
		Result.bOk = true;
		return Result;
	}

	/** Refused for InReason, which is also logged, at Verbose. */
	UE_API static FVerseCodeModelResult Refused(FText InReason);

	explicit operator bool() const { return bOk; }
};

/** What a call that hands out a node answers: the node, or why there is none. */
template <typename TNode>
struct TVerseCodeModelNodeResult
{
	TWeakPtr<TNode> Node;

	/** Why there is no node; empty when there is one. */
	FText Reason;

	template <typename TOther UE_REQUIRES(std::is_convertible_v<TOther*, TNode*>)>
	TVerseCodeModelNodeResult(const TSharedRef<TOther>& InNode)
		: Node(InNode)
	{
	}

	/** A refusal carried over from the call that gave it. */
	TVerseCodeModelNodeResult(const FVerseCodeModelResult& Refusal)
		: Reason(Refusal.Reason)
	{
		check(!Refusal.bOk);
	}

	bool IsValid() const { return Node.IsValid(); }

	TSharedPtr<TNode> Pin() const { return Node.Pin(); }

	FVerseCodeModelResult ToResult() const
	{
		FVerseCodeModelResult Result;
		Result.bOk = IsValid();
		Result.Reason = Reason;
		return Result;
	}

	explicit operator bool() const { return IsValid(); }
};

#undef UE_API
