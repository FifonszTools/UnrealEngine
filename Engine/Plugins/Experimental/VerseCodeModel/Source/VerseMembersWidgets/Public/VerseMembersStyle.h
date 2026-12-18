// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Styling/SlateColor.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FSlateStyleSet;
struct FSlateBrush;
struct FSegmentedControlStyle;

/** The brushes and styles the Verse members panels draw with. */
class FVerseMembersStyle
{
public:
	static void Register();
	static void Unregister();

	static FName GetStyleSetName();

	static VERSEMEMBERSWIDGETS_API const FSlateBrush* GetBrush(FName Name);

	static VERSEMEMBERSWIDGETS_API const FSegmentedControlStyle& GetSegmentedStyle();

	/**
	 * A members row's background at Depth, as the details panel shades its rows (PropertyEditorConstants::GetRowBackgroundColor):
	 * Colors.Panel, or Colors.Dropdown when hovered, lighter at each nesting level and darker again past the fourth.
	 */
	static VERSEMEMBERSWIDGETS_API FSlateColor GetRowBackgroundColor(int32 Depth, bool bIsHovered);

	/** White and rounded, tinted by its border colour: a row's type swatch and colour value. */
	static VERSEMEMBERSWIDGETS_API const FName TypeDotBrushName;

	/** White and rounded 4, tinted: a member row's box. */
	static VERSEMEMBERSWIDGETS_API const FName RowBrushName;

	/** A component card's frame and its inside, rounded 4, in the details panel's grid line (Colors.Recessed) and row (Colors.Panel) colours. */
	static const FName CardFrameBrushName;
	static const FName CardBrushName;

	/** An open edit pane or draft: rounded, in Colors.Header. */
	static const FName PaneBrushName;

	/** The segmented control with its checked segment in Colors.Primary. */
	static const FName SegmentedStyleName;

	/** A value cell whose last write was refused: outlined in the error colour. */
	static VERSEMEMBERSWIDGETS_API const FName ValueCellErrorBrushName;

private:
	static TSharedPtr<FSlateStyleSet> StyleSet;
};
