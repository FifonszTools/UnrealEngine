// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Views/VerseCodeEditorMarshaller.h"

#include "Framework/Text/TextLineHighlight.h"
#include "Containers/UnrealString.h"
#include "Layout/Geometry.h"
#include "Math/UnrealMathUtility.h"
#include "Rendering/DrawElements.h"
#include "Styling/StyleColors.h"

namespace UE::VerseCodeModelTextEditor::Private
{
	/** Above the text's own highlights, such as the selection, so a squiggle under selected text still shows. */
	constexpr int32 SquiggleZOrder = 10;

	/** Half a wave's width and its height, in slate units. */
	constexpr float SquiggleStep = 2.0f;
}

int32 FVerseSquiggleLineHighlighter::OnPaint(const FPaintArgs& Args, const FTextLayout::FLineView& Line, const FVector2D Offset, const float Width, const FTextBlockStyle& DefaultStyle, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const
{
	using namespace UE::VerseCodeModelTextEditor::Private;

	// Offset and Width are scaled to the window, as FTextLayout lays lines out; the paint geometry is not.
	const float InverseScale = Inverse(AllottedGeometry.Scale);
	const FVector2f Location(static_cast<float>(Offset.X), static_cast<float>(Offset.Y + Line.Size.Y) - SquiggleStep * AllottedGeometry.Scale);
	const float LocalWidth = Width * InverseScale;
	if (LocalWidth <= 0.0f)
	{
		return LayerId;
	}

	TArray<FVector2f> Points;
	Points.Reserve(FMath::CeilToInt(LocalWidth / SquiggleStep) + 2);
	bool bUp = false;
	for (float X = 0.0f; X < LocalWidth; X += SquiggleStep)
	{
		Points.Emplace(X, bUp ? 0.0f : SquiggleStep);
		bUp = !bUp;
	}
	Points.Emplace(LocalWidth, bUp ? 0.0f : SquiggleStep);

	FSlateDrawElement::MakeLines(
		OutDrawElements,
		++LayerId,
		AllottedGeometry.ToPaintGeometry(FVector2f(LocalWidth, SquiggleStep), FSlateLayoutTransform(TransformPoint(InverseScale, Location))),
		MoveTemp(Points),
		bParentEnabled ? ESlateDrawEffect::None : ESlateDrawEffect::DisabledEffect,
		Color.GetColor(InWidgetStyle) * InWidgetStyle.GetColorAndOpacityTint(),
		/*bAntialias*/ true,
		/*Thickness*/ 1.0f);

	return LayerId;
}

TSharedRef<FVerseCodeEditorMarshaller> FVerseCodeEditorMarshaller::Create()
{
	return MakeShareable(new FVerseCodeEditorMarshaller());
}

FVerseCodeEditorMarshaller::FVerseCodeEditorMarshaller()
	: FVerseSyntaxHighlighterMarshaller(CreateTokenizer(), GetDefaultSyntaxTextStyle())
	, ErrorHighlighter(MakeShared<FVerseSquiggleLineHighlighter>(FStyleColors::Error))
	, WarningHighlighter(MakeShared<FVerseSquiggleLineHighlighter>(FStyleColors::Warning))
{
}

void FVerseCodeEditorMarshaller::SetSquiggles(TArray<FVerseCodeModelLineSpan> InErrorSpans, TArray<FVerseCodeModelLineSpan> InWarningSpans)
{
	ErrorSpans = MoveTemp(InErrorSpans);
	WarningSpans = MoveTemp(InWarningSpans);
	MakeDirty();
}

void FVerseCodeEditorMarshaller::ParseTokens(const FString& SourceString, FTextLayout& TargetTextLayout, TArray<ISyntaxTokenizer::FTokenizedLine> TokenizedLines)
{
	FVerseSyntaxHighlighterMarshaller::ParseTokens(SourceString, TargetTextLayout, MoveTemp(TokenizedLines));

	// Warnings first, so an error on the same span is drawn over them.
	AddSquiggles(TargetTextLayout, WarningSpans, WarningHighlighter);
	AddSquiggles(TargetTextLayout, ErrorSpans, ErrorHighlighter);
}

void FVerseCodeEditorMarshaller::AddSquiggles(FTextLayout& TargetTextLayout, const TArray<FVerseCodeModelLineSpan>& Spans, const TSharedRef<FVerseSquiggleLineHighlighter>& Highlighter) const
{
	using namespace UE::VerseCodeModelTextEditor::Private;

	const TArray<FTextLayout::FLineModel>& LineModels = TargetTextLayout.GetLineModels();
	for (const FVerseCodeModelLineSpan& Span : Spans)
	{
		if (!LineModels.IsValidIndex(Span.Line))
		{
			continue;
		}

		const int32 LineLength = LineModels[Span.Line].Text->Len();
		const int32 BeginIndex = FMath::Clamp(Span.BeginIndex, 0, LineLength);
		const int32 EndIndex = FMath::Clamp(Span.EndIndex, BeginIndex, LineLength);
		if (EndIndex > BeginIndex)
		{
			TargetTextLayout.AddLineHighlight(FTextLineHighlight(Span.Line, FTextRange(BeginIndex, EndIndex), SquiggleZOrder, Highlighter));
		}
	}
}
