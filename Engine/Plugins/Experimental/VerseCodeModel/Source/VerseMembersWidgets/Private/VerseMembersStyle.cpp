// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseMembersStyle.h"

#include "Brushes/SlateRoundedBoxBrush.h"
#include "CoreGlobals.h"
#include "Styling/AppStyle.h"
#include "Styling/SegmentedControlStyle.h"
#include "Styling/SlateStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"
#include "Styling/StyleDefaults.h"

const FName FVerseMembersStyle::TypeDotBrushName("VerseMembers.TypeDot");
const FName FVerseMembersStyle::RowBrushName("VerseMembers.Row");
const FName FVerseMembersStyle::CardFrameBrushName("VerseMembers.CardFrame");
const FName FVerseMembersStyle::CardBrushName("VerseMembers.Card");
const FName FVerseMembersStyle::PaneBrushName("VerseMembers.Pane");
const FName FVerseMembersStyle::SegmentedStyleName("VerseMembers.Segmented");
const FName FVerseMembersStyle::ValueCellErrorBrushName("VerseMembers.ValueCellError");

TSharedPtr<FSlateStyleSet> FVerseMembersStyle::StyleSet;

void FVerseMembersStyle::Register()
{
	if (StyleSet.IsValid())
	{
		return;
	}

	// Freed only once the editor exits: widgets that outlive a module reload still paint its brushes, and the reloaded module
	// takes back the set the registry still holds rather than making another.
	const auto Hold = [](FSlateStyleSet* Set)
	{
		return TSharedPtr<FSlateStyleSet>(Set, [](FSlateStyleSet* Held)
		{
			if (IsEngineExitRequested())
			{
				delete Held;
			}
		});
	};
	if (const ISlateStyle* Kept = FSlateStyleRegistry::FindSlateStyle(GetStyleSetName()))
	{
		StyleSet = Hold(const_cast<FSlateStyleSet*>(static_cast<const FSlateStyleSet*>(Kept)));
		return;
	}

	StyleSet = Hold(new FSlateStyleSet(GetStyleSetName()));
	StyleSet->Set(TypeDotBrushName, new FSlateRoundedBoxBrush(FLinearColor::White, 3.0f));
	StyleSet->Set(RowBrushName, new FSlateRoundedBoxBrush(FLinearColor::White, 4.0f));
	StyleSet->Set(CardFrameBrushName, new FSlateRoundedBoxBrush(FStyleColors::Recessed, 4.0f));
	StyleSet->Set(CardBrushName, new FSlateRoundedBoxBrush(FStyleColors::Panel, 4.0f));
	StyleSet->Set(PaneBrushName, new FSlateRoundedBoxBrush(FStyleColors::Header, 4.0f));

	FSegmentedControlStyle SegmentedStyle = FAppStyle::Get().GetWidgetStyle<FSegmentedControlStyle>("SegmentedControl");
	for (FCheckBoxStyle* Control : { &SegmentedStyle.ControlStyle, &SegmentedStyle.FirstControlStyle, &SegmentedStyle.LastControlStyle })
	{
		Control->SetCheckedImage(FSlateRoundedBoxBrush(FStyleColors::Primary, 4.0f))
			.SetCheckedHoveredImage(FSlateRoundedBoxBrush(FStyleColors::PrimaryHover, 4.0f))
			.SetCheckedPressedImage(FSlateRoundedBoxBrush(FStyleColors::PrimaryPress, 4.0f));
	}
	StyleSet->Set(SegmentedStyleName, SegmentedStyle);
	StyleSet->Set(ValueCellErrorBrushName, new FSlateRoundedBoxBrush(FLinearColor::Transparent, 2.0f, FStyleColors::Error, 1.0f));

	FSlateStyleRegistry::RegisterSlateStyle(*StyleSet);
}

void FVerseMembersStyle::Unregister()
{
	if (StyleSet.IsValid())
	{
		// Left registered for the reloaded module to take back; freed by the reset when the editor exits.
		if (IsEngineExitRequested())
		{
			FSlateStyleRegistry::UnRegisterSlateStyle(*StyleSet);
		}
		StyleSet.Reset();
	}
}

FSlateColor FVerseMembersStyle::GetRowBackgroundColor(int32 Depth, bool bIsHovered)
{
	int32 ColorIndex = 0;
	int32 Increment = 1;
	for (int32 Level = 0; Level < Depth; ++Level)
	{
		ColorIndex += Increment;
		if (ColorIndex == 0 || ColorIndex == 3)
		{
			Increment = -Increment;
		}
	}

	static const uint8 ColorOffsets[] = { 0, 4, 4 + 2, 6 + 4, 10 + 6 };
	const FColor Base = (bIsHovered ? FStyleColors::Dropdown : FStyleColors::Panel).GetSpecifiedColor().ToFColor(true);
	const uint8 Offset = ColorOffsets[ColorIndex];
	const auto Lighten = [Offset](uint8 Channel) { return static_cast<uint8>(FMath::Min(Channel + Offset, 255)); };
	return FSlateColor(FLinearColor::FromSRGBColor(FColor(Lighten(Base.R), Lighten(Base.G), Lighten(Base.B), Base.A)));
}

const FSlateBrush* FVerseMembersStyle::GetBrush(FName Name)
{
	return StyleSet.IsValid() ? StyleSet->GetBrush(Name) : FStyleDefaults::GetNoBrush();
}

const FSegmentedControlStyle& FVerseMembersStyle::GetSegmentedStyle()
{
	return StyleSet.IsValid() ? StyleSet->GetWidgetStyle<FSegmentedControlStyle>(SegmentedStyleName) : FSegmentedControlStyle::GetDefault();
}

FName FVerseMembersStyle::GetStyleSetName()
{
	static const FName StyleSetName("VerseMembersStyle");
	return StyleSetName;
}
