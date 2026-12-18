// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Write/VerseCodeModelSourceText.h"

namespace UE::VerseCodeModel
{

/**
 * Edits to one source text, each a replacement of one span, gathered in any order and applied together: what no
 * edit covers is copied from the text as it is.
 */
class FSourceSplicer
{
public:
	explicit FSourceSplicer(const FSourceText& InSource)
		: Source(InSource)
	{
	}

	void Replace(const FSourceSpan& Span, FStringView NewText)
	{
		AddSplice(Span, NewText, 0);
	}

	/**
	 * Several insertions at one offset come out by rising Rank, and in the order they were made for one rank: an
	 * insertion that ends the text before the offset is given a lower rank than one that starts the text after it.
	 */
	void Insert(int32 Offset, FStringView NewText, int32 Rank = 0)
	{
		AddSplice(FSourceSpan{ Offset, Offset }, NewText, Rank);
	}

	void Remove(const FSourceSpan& Span)
	{
		Replace(Span, FStringView());
	}

	/** How much of the text the edits gathered so far change. */
	struct FStats
	{
		int32 SpliceNum = 0;

		/** Characters of the text the edits take out. */
		int32 RemovedLen = 0;

		/** Characters the edits put in. */
		int32 WrittenLen = 0;
	};

	FStats GetStats() const
	{
		FStats Stats;
		Stats.SpliceNum = Splices.Num();
		for (const FSplice& Splice : Splices)
		{
			Stats.RemovedLen += Splice.Span.Len();
			Stats.WrittenLen += Splice.NewText.Len();
		}
		return Stats;
	}

	/** False, leaving OutText alone, when two edits cover the same character or one was given a span that is not of the text. */
	bool Apply(FString& OutText) const;

private:
	struct FSplice
	{
		FSourceSpan Span;

		FString NewText;

		int32 Rank = 0;
	};

	void AddSplice(const FSourceSpan& Span, FStringView NewText, int32 Rank);

	const FSourceText& Source;

	TArray<FSplice> Splices;

	bool bHasBadSpan = false;
};

} // namespace UE::VerseCodeModel
