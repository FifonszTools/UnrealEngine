// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Layout/Margin.h"
#include "Layout/Visibility.h"
#include "Math/Color.h"
#include "Misc/Attribute.h"
#include "Styling/SlateColor.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "VerseMembersTypes.h"
#include "Widgets/Input/SComboButton.h"

class IDetailTreeNode;
class SWidget;
struct FSlateBrush;
struct FSlateFontInfo;

/** The pieces a Verse members panel is drawn from, free of any backend: each takes values and calls back with edits. */
namespace UE::VerseMembersWidgets
{
	// The value widths the details panel gives each property editor: SPropertyEditorCombo, SPropertyEditorNumeric,
	// SPropertyEditorText, SPropertyEditorClass, SPropertyEditorArray and SPropertyEditorMap, FColorStructCustomization.
	inline constexpr float DetailsMinWidth = 125.0f;
	inline constexpr float ComboMaxWidth = 400.0f;

	/**
	 * Blueprint pin colour of a Verse type or code model kind name, case-insensitive, an array's or option's by its element;
	 * else FallbackName's, else the default pin's.
	 */
	VERSEMEMBERSWIDGETS_API FLinearColor GetPinTypeColor(const FString& Name, const TCHAR* FallbackName = TEXT("class"));

	/** A Verse token's colour as the code editor draws it; Token names a SyntaxHighlight.Verse.* style (Type, Variable, ...). */
	VERSEMEMBERSWIDGETS_API FSlateColor SyntaxColor(FName Token);

	VERSEMEMBERSWIDGETS_API FSlateFontInfo MonoFont(float Size);

	/**
	 * Widget at its desired width clamped to [MinWidth, MaxWidth] and left aligned, as a details row lays out its value widget;
	 * a narrower column shrinks it, as alignment never arranges a child wider than its slot.
	 */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeDetailsWidth(const TSharedRef<SWidget>& Widget, float MinWidth, float MaxWidth);

	/** A combo button as the details panel draws one, Content as its face. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SComboButton> MakeDetailsCombo(const TSharedRef<SWidget>& Content, const FOnIsOpenChanged& OnMenuOpenChanged = FOnIsOpenChanged());

	/** A borderless icon button; Icon and Color are live attributes. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeBrushButton(const TAttribute<const FSlateBrush*>& Icon, const TAttribute<FText>& ToolTip, TFunction<void()> OnClicked,
		float IconSize = 14.0f, const TAttribute<FSlateColor>& Color = FSlateColor::UseForeground());

	/** MakeBrushButton with the app style's Icon. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeIconButton(FName Icon, const TAttribute<FText>& ToolTip, TFunction<void()> OnClicked, float IconSize = 14.0f,
		const TAttribute<FSlateColor>& Color = FSlateColor::UseForeground());

	/** A row or section menu's ... image: the narrow ellipsis at the editor's 16px icon height, aspect kept. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeMenuIcon();

	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeVarPill();

	/** An open edit pane's or draft's rounded card around Content. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakePaneFrame(const TSharedRef<SWidget>& Content);

	/** A draft under its title, as NEW VARIABLE heads the add-variable draft. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeDraftBox(const TAttribute<FText>& Title, const TSharedRef<SWidget>& Host, TFunction<EVisibility()> GetVisibility);

	/** A row's box in its depth's shade; a line's lightens under the mouse, a group's, under its line, does not. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeDepthBorder(int32 Depth, bool bIsLine, const FMargin& Padding, const TSharedRef<SWidget>& Content);

	/** A type's rounded colour swatch. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeSwatch(const FLinearColor& Color, float Width, float Height);

	/** A type picker's face: Text in the Type token's colour, ending in an ellipsis with a tooltip. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeTypeFace(const FText& Text);

	/** A type picker's face: the type's swatch in Color, then Text as the swatchless face draws it. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeTypeFace(const FLinearColor& Color, const FText& Text);

	/** Text that never wraps: an ellipsis and the whole text as its tooltip when it does not fit. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeClippedText(const FText& Text, const FSlateFontInfo& Font, const FSlateColor& Color);

	/** TypeText in the Verse code editor's syntax colours, ending in an ellipsis with a tooltip; never selectable. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeTypeCode(const FString& TypeText, float FontSize = 8.0f, bool bIsMono = false);

	/** Multi-line mono Verse editor, never wrapping, committed when changed; its corner grip drags its height. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeCodeEditor(const FString& Text, TFunction<void(const FString&)> OnCommitted);

	/** A details combo box, 125 to 400 wide; disabled options are listed greyed with their reason as the tooltip. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeChoicePicker(const TArray<FVerseClassMemberOption>& Options, const FString& Selected, TFunction<void(const FString&)> OnChosen);

	/** MakeChoicePicker as a segmented control, 125 to 400 wide. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeSegmented(const TArray<FVerseClassMemberOption>& Options, const FString& Selected, TFunction<void(const FString&)> OnChosen);

	/** A pane line: Caption in a CaptionWidth column, then Control. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakePaneLine(const FText& Caption, const TSharedRef<SWidget>& Control, float CaptionWidth = 132.0f, const FMargin& CaptionPadding = FMargin(0.0f, 2.0f, 8.0f, 2.0f));

	/** A pane's row tagged Tag: Row padded as a details row, under a 1px Colors.Secondary line unless it is the first. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakePaneRow(const TCHAR* Tag, const TSharedRef<SWidget>& Row, bool bIsFirst);

	/** Read-only pane text: locked text with the reason as its tooltip, never a disabled box. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeLockedText(const FText& Text, const FText& ToolTip = FText::GetEmpty(), bool bIsMono = false, bool bIsSubdued = false);

	/**
	 * A TextField at MakeTextWidth's width that commits on Enter or focus loss, firing only when the text changed. Text IsAccepted
	 * refuses is put back rather than committed.
	 */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeCommitField(const FText& Text, const FText& Hint, TFunction<void(const FString&)> OnCommitted, bool bIsMono = false,
		TFunction<bool(const FString&)> IsAccepted = nullptr);

	/** Field filling its slot up to a details text property's 600, desiring at least its 125; a narrower slot shrinks it. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeTextWidth(const TSharedRef<SWidget>& Field);

	/** Field at a details number property's width, 125, left aligned. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeNumberWidth(const TSharedRef<SWidget>& Field);

	/** A logic value's CheckBox, left aligned. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeLogicEditor(const TAttribute<bool>& bIsChecked, TFunction<void(bool)> OnChanged);

	/**
	 * An @editable_* argument's pane line: a number box (empty for an unset ?t) or checkbox. Write gets the type (`?float` for a
	 * ?t of a float field) and source (`option{0.0}`, `false` for a ?t); bIsFloat adds a float literal's point.
	 */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeEditorSettingLine(const FVerseClassMemberEditorSetting& Setting, bool bIsFloat, bool bIsEditable,
		TFunction<void(const FString& TypeText, const FString& ValueText)> Write);

	/**
	 * A number value's editor as Presentation asks: a spin box, a slider within MinValue and MaxValue, or else a number text field.
	 * OnCommitted gets the committed number as text, once per typed value or drag.
	 */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeNumericEditor(const FString& ValueText, bool bIsInt, const FVerseNumberPresentation& Presentation, const FText& Hint,
		TFunction<void(const FString&)> OnCommitted);

	/** An array or map value's element count, then its + (when bCanAdd) and clear buttons, 170 wide as a details container. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeArrayEditor(int32 Count, const FString& Name, bool bCanAdd, TFunction<void()> OnAdd, TFunction<void()> OnClear, bool bIsMap = false);

	/** Row, the parameter or container element at Index, dragged onto another row of Group's; OnMove gets its position and the one it moves to. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeReorderRow(const void* Group, int32 Index, const TSharedRef<SWidget>& Row, TFunction<void(int32 /*From*/, int32 /*To*/)> OnMove);

	/** A parameter row's first column: the drag handle, then Index. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeParameterIndex(int32 Index);

	/** Why Effect cannot join Stated, as the Verse compiler refuses the pair; empty when it can. */
	VERSEMEMBERSWIDGETS_API FString FindEffectConflict(const TArray<FString>& Stated, const FString& Effect);

	/**
	 * A dropdown of checkboxes, one per option, Stated ticked: a disabled option is shown but cannot be changed, and FindConflict's
	 * reason greys out one that clashes with a ticked one. OnChanged gets the ticked values once the menu closes, if they changed.
	 */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeFlagsPicker(const FName Tag, const TArray<FVerseClassMemberOption>& Options, const TArray<FString>& Stated,
		TFunction<FString(const TArray<FString>& /*Pending*/, const FString& /*Value*/)> FindConflict, TFunction<void(const TArray<FString>&)> OnChanged);

	/** MakeFlagsPicker of the effect specifiers a function may state, conflicts per FindEffectConflict. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeEffectsPicker(const TArray<FString>& Stated, TFunction<void(const TArray<FString>&)> OnChanged);

	/** A banded, collapsible section headed by Title over Body on the recessed colour, as the members panel draws a category. */
	VERSEMEMBERSWIDGETS_API TSharedRef<SWidget> MakeSection(const FText& Title, const TSharedRef<SWidget>& Body);

	/**
	 * A property row generator's Node and its children as depth rows, name then value split at NameColumnFraction, which each
	 * row's divider drags, or its whole-row widget. Filter keeps the rows whose filter strings hold it, with their parents and
	 * children; null when none does.
	 */
	VERSEMEMBERSWIDGETS_API TSharedPtr<SWidget> MakeDetailTreeRows(const TSharedRef<IDetailTreeNode>& Node, int32 Depth, const TSharedRef<float>& NameColumnFraction,
		const FString& Filter = FString());
}
