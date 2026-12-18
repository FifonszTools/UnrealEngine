// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Framework/Text/ISlateLineHighlighter.h"
#include "Styling/SlateColor.h"
#include "Templates/SharedPointer.h"
#include "Text/VerseSyntaxHighlighterMarshaller.h"
#include "Types/VerseCodeModelTextColumn.h"

/** Draws a wavy line under a span of text, as an editor marks a compile error. */
class FVerseSquiggleLineHighlighter final : public ISlateLineHighlighter
{
public:
	explicit FVerseSquiggleLineHighlighter(const FSlateColor& InColor)
		: Color(InColor)
	{
	}

	virtual int32 OnPaint(const FPaintArgs& Args, const FTextLayout::FLineView& Line, const FVector2D Offset, const float Width, const FTextBlockStyle& DefaultStyle, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override;

private:
	FSlateColor Color;
};

/**
 * Verse syntax highlighting, with squiggles under the spans of the last compile's diagnostics. The spans are by
 * string index, already converted from the compiler's byte columns; a span past what a line now holds is clamped,
 * since the text may have changed since the compile.
 */
class FVerseCodeEditorMarshaller final : public FVerseSyntaxHighlighterMarshaller
{
public:
	static TSharedRef<FVerseCodeEditorMarshaller> Create();

	/** Replaces the squiggles; the text is laid out again for them on the next tick. */
	void SetSquiggles(TArray<FVerseCodeModelLineSpan> InErrorSpans, TArray<FVerseCodeModelLineSpan> InWarningSpans);

protected:
	virtual void ParseTokens(const FString& SourceString, FTextLayout& TargetTextLayout, TArray<ISyntaxTokenizer::FTokenizedLine> TokenizedLines) override;

private:
	FVerseCodeEditorMarshaller();

	void AddSquiggles(FTextLayout& TargetTextLayout, const TArray<FVerseCodeModelLineSpan>& Spans, const TSharedRef<FVerseSquiggleLineHighlighter>& Highlighter) const;

	TArray<FVerseCodeModelLineSpan> ErrorSpans;

	TArray<FVerseCodeModelLineSpan> WarningSpans;

	TSharedRef<FVerseSquiggleLineHighlighter> ErrorHighlighter;

	TSharedRef<FVerseSquiggleLineHighlighter> WarningHighlighter;
};
