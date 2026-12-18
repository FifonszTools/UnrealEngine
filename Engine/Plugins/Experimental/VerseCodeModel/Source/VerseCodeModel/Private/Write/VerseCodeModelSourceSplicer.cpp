// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Write/VerseCodeModelSourceSplicer.h"

namespace UE::VerseCodeModel
{

void FSourceSplicer::AddSplice(const FSourceSpan& Span, FStringView NewText, int32 Rank)
{
	// A span that is not of the text makes the edits ones that cannot be applied: the caller has another way to
	// write, and a wrong span is no reason to stop the editor.
	if (!Span.IsValid() || Span.End > Source.Len())
	{
		bHasBadSpan = true;
		return;
	}

	Splices.Add(FSplice{ Span, FString(NewText), Rank });
}

bool FSourceSplicer::Apply(FString& OutText) const
{
	if (bHasBadSpan)
	{
		return false;
	}

	TArray<const FSplice*> Ordered;
	Ordered.Reserve(Splices.Num());
	for (const FSplice& Splice : Splices)
	{
		Ordered.Add(&Splice);
	}

	// An insertion sorts before a replacement starting at the same offset, so that it lands in front of the span
	// the replacement takes out rather than inside it.
	Ordered.StableSort([](const FSplice& A, const FSplice& B)
		{
			if (A.Span.Begin != B.Span.Begin)
			{
				return A.Span.Begin < B.Span.Begin;
			}

			const bool bIsInsertionA = A.Span.Len() == 0;
			const bool bIsInsertionB = B.Span.Len() == 0;
			return bIsInsertionA != bIsInsertionB ? bIsInsertionA : (bIsInsertionA && A.Rank < B.Rank);
		});

	int32 NewLen = Source.Len();
	for (int32 Index = 0; Index < Ordered.Num(); ++Index)
	{
		if (Index > 0 && Ordered[Index]->Span.Begin < Ordered[Index - 1]->Span.End)
		{
			return false;
		}

		NewLen += Ordered[Index]->NewText.Len() - Ordered[Index]->Span.Len();
	}

	FString Result;
	Result.Reserve(NewLen);

	const FString& Text = Source.GetText();
	int32 Copied = 0;
	for (const FSplice* Splice : Ordered)
	{
		Result.AppendChars(*Text + Copied, Splice->Span.Begin - Copied);
		Result.Append(Splice->NewText);
		Copied = Splice->Span.End;
	}
	Result.AppendChars(*Text + Copied, Text.Len() - Copied);

	OutText = MoveTemp(Result);
	return true;
}

} // namespace UE::VerseCodeModel
