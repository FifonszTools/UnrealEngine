// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseMembersWidgets.h"

#include "Containers/Map.h"
#include "Containers/Ticker.h"
#include "DragAndDrop/DecoratedDragDropOp.h"
#include "GraphEditorSettings.h"
#include "IDetailTreeNode.h"
#include "Internationalization/Regex.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateStyleRegistry.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"
#include "Styling/StyleDefaults.h"
#include "Text/VerseSyntaxHighlighterMarshaller.h"
#include "Types/ISlateMetaData.h"
#include "VerseMembersStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VerseClassMembersWidgets"

namespace UE::VerseMembersWidgets
{
	constexpr float TextMaxWidth = 600.0f;
	constexpr float ContainerWidth = 170.0f;


TOptional<FString> UnwrapOption(const FString& Text)
{
	FString Rest = Text.TrimStartAndEnd();
	if (!Rest.RemoveFromStart(TEXT("option"), ESearchCase::CaseSensitive))
	{
		return {};
	}
	Rest.TrimStartInline();
	if (!Rest.StartsWith(TEXT("{")) || !Rest.EndsWith(TEXT("}")))
	{
		return {};
	}
	return Rest.Mid(1, Rest.Len() - 2).TrimStartAndEnd();
}

bool IsNumberText(const FString& Text, bool bWhole)
{
	static const FRegexPattern Whole(TEXT("^\\s*[+-]?[0-9]+\\s*$"));
	static const FRegexPattern Real(TEXT("^\\s*[+-]?([0-9]+\\.?[0-9]*|\\.[0-9]+)([eE][+-]?[0-9]+)?\\s*$"));
	FRegexMatcher Matcher(bWhole ? Whole : Real, Text);
	return Matcher.FindNext();
}

FLinearColor GetPinTypeColor(const FString& Name, const TCHAR* FallbackName)
{
	using FPinColor = FLinearColor UGraphEditorSettings::*;
	static const TMap<FString, FPinColor> PinColors = {
		{ TEXT("logic"), &UGraphEditorSettings::BooleanPinTypeColor },
		{ TEXT("int"), &UGraphEditorSettings::IntPinTypeColor },
		{ TEXT("float"), &UGraphEditorSettings::RealPinTypeColor },
		{ TEXT("rational"), &UGraphEditorSettings::RealPinTypeColor },
		{ TEXT("string"), &UGraphEditorSettings::StringPinTypeColor },
		{ TEXT("message"), &UGraphEditorSettings::TextPinTypeColor },
		{ TEXT("char"), &UGraphEditorSettings::BytePinTypeColor },
		{ TEXT("char8"), &UGraphEditorSettings::BytePinTypeColor },
		{ TEXT("char32"), &UGraphEditorSettings::BytePinTypeColor },
		{ TEXT("enum"), &UGraphEditorSettings::BytePinTypeColor },
		{ TEXT("reference"), &UGraphEditorSettings::BytePinTypeColor },
		{ TEXT("color"), &UGraphEditorSettings::StructPinTypeColor },
		{ TEXT("struct"), &UGraphEditorSettings::StructPinTypeColor },
		{ TEXT("class"), &UGraphEditorSettings::ObjectPinTypeColor },
		{ TEXT("object"), &UGraphEditorSettings::ObjectPinTypeColor },
		{ TEXT("archetype"), &UGraphEditorSettings::ObjectPinTypeColor },
		{ TEXT("named"), &UGraphEditorSettings::ObjectPinTypeColor },
		{ TEXT("asset"), &UGraphEditorSettings::ObjectPinTypeColor },
		{ TEXT("subtype"), &UGraphEditorSettings::ClassPinTypeColor },
		{ TEXT("interface"), &UGraphEditorSettings::InterfacePinTypeColor },
		{ TEXT("void"), &UGraphEditorSettings::DefaultPinTypeColor },
	};
	FString Held = Name;
	while (Held.RemoveFromStart(TEXT("[]")) || Held.RemoveFromStart(TEXT("?")))
	{}
	const FPinColor* Found = PinColors.Find(Held);
	Found = Found != nullptr ? Found : PinColors.Find(FallbackName);
	// The alpha of a pin color is its wire's thickness, not an opacity.
	return (GetDefault<UGraphEditorSettings>()->*(Found != nullptr ? *Found : &UGraphEditorSettings::DefaultPinTypeColor)).CopyWithNewOpacity(1.0f);
}

namespace
{

/** Font of a dropdown's face and rows, shared with the type picker's face and the captions. */
FSlateFontInfo GetComboFont()
{
	return FAppStyle::Get().GetFontStyle("NormalFont");
}

/** A details combo's face text, the whole text as its tooltip. */
TSharedRef<SWidget> MakeComboText(const TAttribute<FText>& Text)
{
	return SNew(STextBlock)
		.Text(Text)
		.ToolTipText(Text)
		.Font(GetComboFont())
		.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
}

/** Sets every Verse marshaller token style to Font. */
void SetSyntaxFont(FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle& Style, const FSlateFontInfo& Font)
{
	using FSyntaxTextStyle = FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle;
	FTextBlockStyle FSyntaxTextStyle::* const Tokens[] = {
		&FSyntaxTextStyle::NormalTextStyle, &FSyntaxTextStyle::LineCommentTextStyle, &FSyntaxTextStyle::BlockCommentTextStyle,
		&FSyntaxTextStyle::PathTextStyle, &FSyntaxTextStyle::DeclarationKeywordTextStyle, &FSyntaxTextStyle::ControlKeywordTextStyle,
		&FSyntaxTextStyle::LogicalOperatorTextStyle, &FSyntaxTextStyle::TypeKeywordTextStyle, &FSyntaxTextStyle::DefinitionTextStyle,
		&FSyntaxTextStyle::VariableTextStyle, &FSyntaxTextStyle::PunctuationTextStyle, &FSyntaxTextStyle::NumberTextStyle,
		&FSyntaxTextStyle::CharacterTextStyle, &FSyntaxTextStyle::UnitTextStyle, &FSyntaxTextStyle::StringTextStyle,
		&FSyntaxTextStyle::EscapeTextStyle, &FSyntaxTextStyle::InvalidTextStyle, &FSyntaxTextStyle::BraceTextStyle,
		&FSyntaxTextStyle::BracketTextStyle, &FSyntaxTextStyle::ParenthesisTextStyle, &FSyntaxTextStyle::OperatorTextStyle,
	};
	for (FTextBlockStyle FSyntaxTextStyle::* Token : Tokens)
	{
		(Style.*Token).SetFont(Font);
	}
}

class FVerseParameterDragDropOp : public FDecoratedDragDropOp
{
public:
	DRAG_DROP_OPERATOR_TYPE(FVerseParameterDragDropOp, FDecoratedDragDropOp)

	static TSharedRef<FVerseParameterDragDropOp> New(const void* InGroup, int32 InIndex)
	{
		const TSharedRef<FVerseParameterDragDropOp> Operation = MakeShared<FVerseParameterDragDropOp>();
		Operation->Group = InGroup;
		Operation->Index = InIndex;
		Operation->DefaultHoverText = FText::Format(LOCTEXT("MoveRowDrag", "Move {0}"), FText::AsNumber(InIndex));
		Operation->CurrentHoverText = Operation->DefaultHoverText;
		Operation->Construct();
		return Operation;
	}

	const void* Group = nullptr;
	int32 Index = INDEX_NONE;
};

/** A parameter row that is dragged by any press its children leave, and takes a drop of another of its Group's. */
class SVerseParameterDragRow : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseParameterDragRow) {}
		SLATE_DEFAULT_SLOT(FArguments, Content)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const void* InGroup, int32 InIndex, TFunction<void(int32, int32)> InOnMove)
	{
		Group = InGroup;
		Index = InIndex;
		OnMove = MoveTemp(InOnMove);
		ChildSlot[InArgs._Content.Widget];
	}

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
	{
		return MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton ? FReply::Handled().DetectDrag(SharedThis(this), EKeys::LeftMouseButton) : FReply::Unhandled();
	}

	virtual FReply OnDragDetected(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
	{
		return FReply::Handled().BeginDragDrop(FVerseParameterDragDropOp::New(Group, Index));
	}

	virtual FReply OnDragOver(const FGeometry& MyGeometry, const FDragDropEvent& DragDropEvent) override
	{
		const TSharedPtr<FVerseParameterDragDropOp> Operation = GetAccepted(DragDropEvent);
		DropFrom = Operation.IsValid() ? Operation->Index : INDEX_NONE;
		return Operation.IsValid() ? FReply::Handled() : FReply::Unhandled();
	}

	virtual void OnDragLeave(const FDragDropEvent& DragDropEvent) override
	{
		DropFrom = INDEX_NONE;
	}

	virtual FReply OnDrop(const FGeometry& MyGeometry, const FDragDropEvent& DragDropEvent) override
	{
		DropFrom = INDEX_NONE;
		const TSharedPtr<FVerseParameterDragDropOp> Operation = GetAccepted(DragDropEvent);
		if (!Operation.IsValid())
		{
			return FReply::Unhandled();
		}
		OnMove(Operation->Index, Index);
		return FReply::Handled();
	}

	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements,
		int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
	{
		LayerId = SCompoundWidget::OnPaint(Args, AllottedGeometry, MyCullingRect, OutDrawElements, LayerId, InWidgetStyle, bParentEnabled);
		if (DropFrom != INDEX_NONE)
		{
			// The line marks where the parameter lands: below this row when it moves down, above when it moves up.
			const FVector2f Size = AllottedGeometry.GetLocalSize();
			const float Top = DropFrom < Index ? Size.Y - 2.0f : 0.0f;
			FSlateDrawElement::MakeBox(OutDrawElements, ++LayerId, AllottedGeometry.ToPaintGeometry(FVector2f(Size.X, 2.0f), FSlateLayoutTransform(FVector2f(0.0f, Top))),
				FAppStyle::GetBrush("WhiteBrush"), ESlateDrawEffect::None, FStyleColors::Select.GetSpecifiedColor());
		}
		return LayerId;
	}

private:
	TSharedPtr<FVerseParameterDragDropOp> GetAccepted(const FDragDropEvent& DragDropEvent) const
	{
		const TSharedPtr<FVerseParameterDragDropOp> Operation = DragDropEvent.GetOperationAs<FVerseParameterDragDropOp>();
		return Operation.IsValid() && Operation->Group == Group && Operation->Index != Index ? Operation : nullptr;
	}

	const void* Group = nullptr;
	int32 Index = INDEX_NONE;
	int32 DropFrom = INDEX_NONE;
	TFunction<void(int32, int32)> OnMove;
};

/** A text area's corner grip: dragging it sets Height, at least MinHeight. */
class SVerseResizeCorner : public SLeafWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseResizeCorner) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const TSharedRef<float>& InHeight, float InMinHeight)
	{
		Height = InHeight;
		MinHeight = InMinHeight;
	}

	virtual FVector2D ComputeDesiredSize(float) const override
	{
		return FVector2D(12.0f);
	}

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
	{
		if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
		{
			return FReply::Unhandled();
		}
		DragStartY = MouseEvent.GetScreenSpacePosition().Y;
		DragStartHeight = *Height;
		return FReply::Handled().CaptureMouse(SharedThis(this));
	}

	virtual FReply OnMouseMove(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
	{
		if (!HasMouseCapture())
		{
			return FReply::Unhandled();
		}
		// In screen space: the grip moves with the height it sets.
		*Height = FMath::Max(MinHeight, DragStartHeight + (MouseEvent.GetScreenSpacePosition().Y - DragStartY) / MyGeometry.Scale);
		return FReply::Handled();
	}

	virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
	{
		return HasMouseCapture() ? FReply::Handled().ReleaseMouseCapture() : FReply::Unhandled();
	}

	virtual FCursorReply OnCursorQuery(const FGeometry& MyGeometry, const FPointerEvent& CursorEvent) const override
	{
		return FCursorReply::Cursor(EMouseCursor::ResizeSouthEast);
	}

	virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements,
		int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
	{
		// Two diagonal strokes, as a text area's grip.
		const FVector2f Size = AllottedGeometry.GetLocalSize();
		FLinearColor Color = FStyleColors::Foreground.GetSpecifiedColor();
		Color.A *= IsHovered() || HasMouseCapture() ? 1.0f : 0.5f;
		for (const float Inset : { 2.0f, 6.0f })
		{
			FSlateDrawElement::MakeLines(OutDrawElements, LayerId, AllottedGeometry.ToPaintGeometry(),
				TArray<FVector2f>{ FVector2f(Size.X - 2.0f, Inset), FVector2f(Inset, Size.Y - 2.0f) }, ESlateDrawEffect::None, Color, true, 1.0f);
		}
		return LayerId;
	}

private:
	TSharedPtr<float> Height;
	float MinHeight = 0.0f;
	float DragStartY = 0.0f;
	float DragStartHeight = 0.0f;
};

} // namespace

TSharedRef<SWidget> MakeDetailsWidth(const TSharedRef<SWidget>& Widget, float MinWidth, float MaxWidth)
{
	return SNew(SBox)
		.HAlign(HAlign_Left)
		[
			SNew(SBox)
				.MinDesiredWidth(MinWidth)
				.MaxDesiredWidth(MaxWidth)
				[
					Widget
				]
		];
}

TSharedRef<SComboButton> MakeDetailsCombo(const TSharedRef<SWidget>& Content, const FOnIsOpenChanged& OnMenuOpenChanged)
{
	const FComboBoxStyle& Style = FAppStyle::Get().GetWidgetStyle<FComboBoxStyle>("ComboBox");
	return SNew(SComboButton)
		.ComboButtonStyle(&Style.ComboButtonStyle)
		.ContentPadding(Style.ContentPadding)
		.OnMenuOpenChanged(OnMenuOpenChanged)
		.ButtonContent()
		[
			Content
		];
}

TSharedRef<SWidget> MakeVarPill()
{
	// SolarisEditor's, found by name: the kit does not depend on SolarisEditor.
	static const FName PillName("SolarisEditor.VerseVarBackground");
	const FSlateBrush* PillBrush = nullptr;
	FSlateStyleRegistry::IterateAllStyles([&PillBrush](const ISlateStyle& Style)
	{
		PillBrush = Style.GetOptionalBrush(PillName, nullptr, nullptr);
		return PillBrush == nullptr;
	});
	return SNew(SBorder)
		.BorderImage(PillBrush != nullptr ? PillBrush : FAppStyle::GetBrush("NoBorder"))
		.Padding(FMargin(6.0f, 1.0f))
		.HAlign(HAlign_Center)
		[
			SNew(STextBlock).Text(LOCTEXT("VarPill", "var")).Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
		];
}

TSharedRef<SWidget> MakePaneFrame(const TSharedRef<SWidget>& Content)
{
	return SNew(SBorder)
		.BorderImage(FVerseMembersStyle::GetBrush(FVerseMembersStyle::PaneBrushName))
		.Padding(FMargin(0.0f, 2.0f))
		[
			Content
		];
}

TSharedRef<SWidget> MakeDraftBox(const TAttribute<FText>& Title, const TSharedRef<SWidget>& Host, TFunction<EVisibility()> GetVisibility)
{
	return SNew(SBorder)
		.BorderImage(FVerseMembersStyle::GetBrush(FVerseMembersStyle::CardFrameBrushName))
		.Padding(FMargin(4.0f))
		.Visibility_Lambda(MoveTemp(GetVisibility))
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot().AutoHeight().Padding(FMargin(2.0f, 0.0f, 2.0f, 4.0f))
			[
				SNew(STextBlock).Text(Title).Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
			]
			+ SVerticalBox::Slot().AutoHeight()[Host]
		];
}

TSharedRef<SWidget> MakeDepthBorder(int32 Depth, bool bIsLine, const FMargin& Padding, const TSharedRef<SWidget>& Content)
{
	const TSharedRef<SBorder> Border = SNew(SBorder)
		.BorderImage(FVerseMembersStyle::GetBrush(FVerseMembersStyle::RowBrushName))
		.Padding(Padding)
		[
			Content
		];
	Border->SetBorderBackgroundColor(TAttribute<FSlateColor>::CreateLambda([Depth, bIsLine, WeakBorder = TWeakPtr<SBorder>(Border)]()
	{
		const TSharedPtr<SBorder> Pinned = WeakBorder.Pin();
		return FVerseMembersStyle::GetRowBackgroundColor(Depth, bIsLine && Pinned.IsValid() && Pinned->IsHovered());
	}));
	return Border;
}

FSlateColor SyntaxColor(FName Token)
{
	const FName StyleName(*FString::Printf(TEXT("SyntaxHighlight.Verse.%s"), *Token.ToString()));
	return FAppStyle::Get().GetWidgetStyle<FTextBlockStyle>(StyleName).ColorAndOpacity;
}

FSlateFontInfo MonoFont(float Size)
{
	return FCoreStyle::GetDefaultFontStyle("Mono", Size);
}

TSharedRef<SWidget> MakeBrushButton(const TAttribute<const FSlateBrush*>& Icon, const TAttribute<FText>& ToolTip, TFunction<void()> OnClicked,
	float IconSize, const TAttribute<FSlateColor>& Color)
{
	return SNew(SButton)
		.ButtonStyle(FAppStyle::Get(), "SimpleButton")
		.ContentPadding(FMargin(2.0f))
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		.ToolTipText(ToolTip)
		.OnClicked_Lambda([OnClicked = MoveTemp(OnClicked)]()
		{
			OnClicked();
			return FReply::Handled();
		})
		[
			SNew(SImage)
				.Image(Icon)
				.DesiredSizeOverride(FVector2D(IconSize))
				.ColorAndOpacity(Color)
		];
}

TSharedRef<SWidget> MakeIconButton(FName Icon, const TAttribute<FText>& ToolTip, TFunction<void()> OnClicked, float IconSize,
	const TAttribute<FSlateColor>& Color)
{
	const FSlateBrush* Brush = FAppStyle::Get().GetOptionalBrush(Icon, nullptr, nullptr);
	return MakeBrushButton(TAttribute<const FSlateBrush*>(Brush != nullptr ? Brush : FAppStyle::GetBrush("Icons.Help")), ToolTip, MoveTemp(OnClicked), IconSize, Color);
}

TSharedRef<SWidget> MakeMenuIcon()
{
	const FSlateBrush* Brush = FAppStyle::GetBrush("Icons.EllipsisVerticalNarrow");
	const FVector2D ImageSize(Brush->GetImageSize());
	constexpr double Height = 16.0;
	return SNew(SImage)
		.Image(Brush)
		.DesiredSizeOverride(FVector2D(ImageSize.Y > 0.0 ? Height * ImageSize.X / ImageSize.Y : Height, Height))
		.ColorAndOpacity(FSlateColor::UseForeground());
}

TSharedRef<SWidget> MakeSwatch(const FLinearColor& Color, float Width, float Height)
{
	return SNew(SBox)
		.WidthOverride(Width)
		.HeightOverride(Height)
		[
			SNew(SBorder)
				.BorderImage(FVerseMembersStyle::GetBrush(FVerseMembersStyle::TypeDotBrushName))
				.BorderBackgroundColor(Color)
		];
}

TSharedRef<SWidget> MakeTypeFace(const FText& Text)
{
	return SNew(SBox)
		.Padding(2.0f)
		[
			MakeClippedText(Text, FAppStyle::Get().GetFontStyle("NormalFont"), SyntaxColor("Type"))
		];
}

TSharedRef<SWidget> MakeTypeFace(const FLinearColor& Color, const FText& Text)
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(2.0f)[MakeSwatch(Color, 12.0f, 6.0f)]
		+ SHorizontalBox::Slot().FillContentWidth(0.0f, 1.0f).VAlign(VAlign_Center)[MakeTypeFace(Text)];
}

TSharedRef<SWidget> MakeClippedText(const FText& Text, const FSlateFontInfo& Font, const FSlateColor& Color)
{
	return SNew(STextBlock)
		.Text(Text)
		.ToolTipText(Text)
		.Font(Font)
		.ColorAndOpacity(Color)
		.OverflowPolicy(ETextOverflowPolicy::Ellipsis);
}

TSharedRef<SWidget> MakeTypeCode(const FString& TypeText, float FontSize, bool bIsMono)
{
	FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle Style = FVerseSyntaxHighlighterMarshaller::GetDefaultSyntaxTextStyle();
	SetSyntaxFont(Style, bIsMono ? MonoFont(FontSize) : FCoreStyle::GetDefaultFontStyle("Regular", FontSize));
	// Only a text box takes a highlighting marshaller; hit test invisible, it can be neither focused nor selected, and the border shows the tooltip.
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("NoBorder"))
		.Padding(0.0f)
		.ToolTipText(FText::FromString(TypeText))
		[
			SNew(SMultiLineEditableText)
				.Visibility(EVisibility::HitTestInvisible)
				.Text(FText::FromString(TypeText))
				.IsReadOnly(true)
				.AutoWrapText(false)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				.Marshaller(FVerseSyntaxHighlighterMarshaller::Create(Style))
		];
}

TSharedRef<SWidget> MakeCodeEditor(const FString& Text, TFunction<void(const FString&)> OnCommitted)
{
	FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle Style = FVerseSyntaxHighlighterMarshaller::GetDefaultSyntaxTextStyle();
	SetSyntaxFont(Style, MonoFont(10.0f));
	const TSharedRef<SWidget> Editor = SNew(SMultiLineEditableTextBox)
		.Text(FText::FromString(Text))
		.Font(MonoFont(10.0f))
		.AutoWrapText(false)
		.Marshaller(FVerseSyntaxHighlighterMarshaller::Create(Style))
		.OnTextCommitted_Lambda([Text, OnCommitted = MoveTemp(OnCommitted)](const FText& NewText, ETextCommit::Type CommitType)
		{
			if (CommitType != ETextCommit::OnCleared && !NewText.ToString().Equals(Text, ESearchCase::CaseSensitive))
			{
				OnCommitted(NewText.ToString());
			}
		});

	// Sized to its text at first; the grip in its corner drags it taller or shorter.
	constexpr float MinHeight = 32.0f;
	int32 Lines = 1;
	for (const TCHAR Char : Text)
	{
		Lines += Char == TEXT('\n') ? 1 : 0;
	}
	const TSharedRef<float> Height = MakeShared<float>(FMath::Max(MinHeight, Lines * 15.0f + 12.0f));
	return SNew(SBox)
		.HeightOverride_Lambda([Height]() { return FOptionalSize(*Height); })
		[
			SNew(SOverlay)
			+ SOverlay::Slot()[Editor]
			+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Bottom).Padding(1.0f)
			[
				SNew(SVerseResizeCorner, Height, MinHeight).AddMetaData<FTagMetaData>(FTagMetaData(TEXT("body:resize")))
			]
		];
}

TSharedRef<SWidget> MakeChoicePicker(const TArray<FVerseClassMemberOption>& Options, const FString& Selected, TFunction<void(const FString&)> OnChosen)
{
	using FOptionPtr = TSharedPtr<FVerseClassMemberOption>;
	using SChoiceComboBox = SComboBox<FOptionPtr>;

	// The row generator holds the list, so it lives as long as the combo that reads it.
	const TSharedRef<TArray<FOptionPtr>> Items = MakeShared<TArray<FOptionPtr>>();
	FOptionPtr Held;
	for (const FVerseClassMemberOption& Option : Options)
	{
		Items->Add(MakeShared<FVerseClassMemberOption>(Option));
		if (Option.Value == Selected)
		{
			Held = Items->Last();
		}
	}

	const TSharedRef<TWeakPtr<SChoiceComboBox>> WeakComboBox = MakeShared<TWeakPtr<SChoiceComboBox>>();
	const TSharedRef<SChoiceComboBox> ComboBox = SNew(SChoiceComboBox)
		.OptionsSource(&Items.Get())
		.InitiallySelectedItem(Held)
		.OnGenerateWidget_Lambda([Items](FOptionPtr Option) -> TSharedRef<SWidget>
		{
			return SNew(STextBlock)
				.Text(FText::FromString(Option->Label))
				.ToolTipText(FText::FromString(Option->ToolTip))
				.Font(GetComboFont())
				.IsEnabled(Option->bIsEnabled)
				.AddMetaData<FTagMetaData>(FTagMetaData(*(TEXT("option:") + Option->Value)));
		})
		// The combo only reports a change, so choosing the held option again is no edit and keeps what the source wrote with it.
		.OnSelectionChanged_Lambda([WeakComboBox, Held, OnChosen = MoveTemp(OnChosen)](FOptionPtr Option, ESelectInfo::Type)
		{
			const TSharedPtr<SChoiceComboBox> Pinned = WeakComboBox->Pin();
			if (!Option.IsValid() || !Pinned.IsValid())
			{
				return;
			}
			if (!Option->bIsEnabled)
			{
				Pinned->SetSelectedItem(Held);
				return;
			}
			// OnChosen may rebuild the pane, and the combo still closes its list once this returns.
			FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([KeepAlive = Pinned](float) mutable
			{
				KeepAlive.Reset();
				return false;
			}));
			OnChosen(Option->Value);
		})
		[
			MakeComboText(FText::FromString(Held.IsValid() ? Held->Label : Selected))
		];
	*WeakComboBox = ComboBox;
	return MakeDetailsWidth(ComboBox, DetailsMinWidth, ComboMaxWidth);
}

TSharedRef<SWidget> MakeSegmented(const TArray<FVerseClassMemberOption>& Options, const FString& Selected, TFunction<void(const FString&)> OnChosen)
{
	const TSharedRef<SSegmentedControl<FString>> Control = SNew(SSegmentedControl<FString>)
		.Style(&FVerseMembersStyle::GetSegmentedStyle())
		.Value(Selected)
		.OnValueChanged_Lambda([OnChosen = MoveTemp(OnChosen)](FString NewValue)
		{
			OnChosen(NewValue);
		});
	for (const FVerseClassMemberOption& Option : Options)
	{
		// A segment cannot be disabled, so a disabled option is shown only while it is held.
		if (Option.bIsEnabled || Option.Value == Selected)
		{
			Control->AddSlot(Option.Value).Text(FText::FromString(Option.Label));
		}
	}
	return MakeDetailsWidth(Control, DetailsMinWidth, ComboMaxWidth);
}

TSharedRef<SWidget> MakePaneLine(const FText& Caption, const TSharedRef<SWidget>& Control, float CaptionWidth, const FMargin& CaptionPadding)
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
		[
			SNew(SBox)
				.WidthOverride(CaptionWidth)
				.Padding(CaptionPadding)
				[
					SNew(STextBlock)
						.Text(Caption)
						.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				]
		]
		+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
		[
			Control
		];
}

TSharedRef<SWidget> MakePaneRow(const TCHAR* Tag, const TSharedRef<SWidget>& Row, bool bIsFirst)
{
	return SNew(SVerticalBox)
		.AddMetaData<FTagMetaData>(FTagMetaData(Tag))
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SBox)
				.HeightOverride(1.0f)
				.Visibility(bIsFirst ? EVisibility::Collapsed : EVisibility::Visible)
				[
					SNew(SImage).Image(FAppStyle::GetBrush("WhiteBrush")).ColorAndOpacity(FStyleColors::Secondary)
				]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(FMargin(8.0f, 2.0f))[Row];
}



TSharedRef<SWidget> MakeLockedText(const FText& Text, const FText& ToolTip, bool bIsMono, bool bIsSubdued)
{
	return SNew(SHorizontalBox)
		.AddMetaData<FTagMetaData>(FTagMetaData(TEXT("locked")))
		+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			SNew(SImage)
				.Image(FAppStyle::GetBrush("Icons.Lock"))
				.DesiredSizeOverride(FVector2D(12.0f))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		]
		+ SHorizontalBox::Slot().FillContentWidth(0.0f, 1.0f).VAlign(VAlign_Center)
		[
			SNew(STextBlock)
				.Text(Text)
				.ToolTipText(ToolTip.IsEmpty() ? Text : ToolTip)
				.Font(bIsMono ? MonoFont(10.0f) : FAppStyle::Get().GetFontStyle("NormalFont"))
				.ColorAndOpacity(bIsSubdued ? FSlateColor::UseSubduedForeground() : FSlateColor::UseForeground())
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
		];
}

TSharedRef<SWidget> MakeCommitField(const FText& Text, const FText& Hint, TFunction<void(const FString&)> OnCommitted, bool bIsMono,
	TFunction<bool(const FString&)> IsAccepted)
{
	// The last committed text: a callback may keep this box rather than rebuild it.
	const TSharedRef<FString> Baseline = MakeShared<FString>(Text.ToString());
	const TSharedRef<TWeakPtr<SEditableTextBox>> WeakTextBox = MakeShared<TWeakPtr<SEditableTextBox>>();
	const TSharedRef<SEditableTextBox> TextBox = SNew(SEditableTextBox)
		.Text(Text)
		.HintText(Hint)
		.OnTextCommitted_Lambda([Baseline, WeakTextBox, OnCommitted = MoveTemp(OnCommitted), IsAccepted = MoveTemp(IsAccepted)](const FText& NewText,
			ETextCommit::Type CommitType)
		{
			const FString Committed = NewText.ToString();
			if (CommitType == ETextCommit::OnCleared || Committed.Equals(*Baseline, ESearchCase::CaseSensitive))
			{
				return;
			}
			if (IsAccepted && !IsAccepted(Committed))
			{
				if (const TSharedPtr<SEditableTextBox> PinnedTextBox = WeakTextBox->Pin())
				{
					PinnedTextBox->SetText(FText::FromString(*Baseline));
				}
				return;
			}
			const TSharedRef<FString> HeldBaseline = Baseline;
			OnCommitted(Committed);
			*HeldBaseline = Committed;
		});
	*WeakTextBox = TextBox;
	if (bIsMono)
	{
		TextBox->SetFont(MonoFont(10.0f));
	}
	return MakeTextWidth(TextBox);
}

TSharedRef<SWidget> MakeTextWidth(const TSharedRef<SWidget>& Field)
{
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1.0f).MaxWidth(TextMaxWidth)
		[
			SNew(SBox)
				.MinDesiredWidth(DetailsMinWidth)
				[
					Field
				]
		];
}

TSharedRef<SWidget> MakeNumberWidth(const TSharedRef<SWidget>& Field)
{
	return MakeDetailsWidth(Field, DetailsMinWidth, DetailsMinWidth);
}

TSharedRef<SWidget> MakeLogicEditor(const TAttribute<bool>& bIsChecked, TFunction<void(bool)> OnChanged)
{
	// SPropertyEditorBool gives no width: the box alone, not stretched across a filling slot.
	return SNew(SBox)
		.HAlign(HAlign_Left)
		[
			SNew(SCheckBox)
				.IsChecked_Lambda([bIsChecked]()
				{
					return bIsChecked.Get() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged_Lambda([OnChanged = MoveTemp(OnChanged)](ECheckBoxState State)
				{
					OnChanged(State == ECheckBoxState::Checked);
				})
		];
}

TSharedRef<SWidget> MakeEditorSettingLine(const FVerseClassMemberEditorSetting& Setting, bool bIsFloat, bool bIsEditable,
	TFunction<void(const FString& TypeText, const FString& ValueText)> WriteTyped)
{
	const bool bIsOption = Setting.Kind == TEXT("option");
	const FString TypeText = bIsOption ? FString(bIsFloat ? TEXT("?float") : TEXT("?int")) : Setting.Kind;
	const bool bIsFloatValue = bIsOption ? bIsFloat : Setting.Kind == TEXT("float");
	const auto Write = [TypeText, WriteTyped = MoveTemp(WriteTyped)](const FString& ValueText) { WriteTyped(TypeText, ValueText); };
	FString Shown = Setting.ValueText;
	if (bIsOption)
	{
		Shown = UnwrapOption(Shown).Get(FString());
	}

	TSharedRef<SWidget> Control = SNullWidget::NullWidget;
	if (!bIsEditable)
	{
		Control = MakeLockedText(FText::FromString(Shown), FText::GetEmpty(), true, /*bIsSubdued*/ true);
	}
	else if (Setting.Kind == TEXT("logic"))
	{
		// Held here, so a draft that is not read back shows the click.
		const TSharedRef<bool> bIsChecked = MakeShared<bool>(Setting.ValueText == TEXT("true"));
		Control = MakeLogicEditor(TAttribute<bool>::CreateLambda([bIsChecked]() { return *bIsChecked; }), [bIsChecked, Write](bool bValue)
		{
			*bIsChecked = bValue;
			Write(bValue ? TEXT("true") : TEXT("false"));
		});
	}
	else if (Setting.Kind == TEXT("message"))
	{
		// The text itself; empty takes the argument out.
		Control = MakeCommitField(FText::FromString(Shown), FText::GetEmpty(), [Write](const FString& Value) { Write(Value.TrimStartAndEnd()); });
	}
	else
	{
		Control = MakeCommitField(FText::FromString(Shown), bIsOption ? LOCTEXT("SettingUnset", "None") : FText::GetEmpty(), [Write, bIsOption, bIsFloatValue](const FString& Value)
		{
			FString Number = Value.TrimStartAndEnd();
			// A float literal needs its point: 2 is an int to Verse.
			if (bIsFloatValue && !Number.IsEmpty() && !Number.Contains(TEXT(".")) && !Number.Contains(TEXT("e"), ESearchCase::IgnoreCase))
			{
				Number += TEXT(".0");
			}
			Write(!bIsOption ? Number : Number.IsEmpty() ? FString(TEXT("false")) : FString::Printf(TEXT("option{%s}"), *Number));
		}, /*bIsMono*/ true, [bIsOption, bIsFloatValue](const FString& Value)
		{
			const FString Number = Value.TrimStartAndEnd();
			return Number.IsEmpty() ? bIsOption : IsNumberText(Number, !bIsFloatValue);
		});
	}
	Control->SetToolTipText(FText::FromString(Setting.ToolTip));
	return MakePaneLine(FText::FromString(FName::NameToDisplayString(Setting.Name, false)), Control);
}

/** An int's (bIsWhole) or a float's number text box, committing trimmed text that is wholly a changed number; other text is put back. */
static TSharedRef<SWidget> MakeNumberField(const FText& Text, const FText& Hint, TFunction<void(const FString&)> OnCommitted, bool bIsWhole)
{
	const TSharedRef<FString> Baseline = MakeShared<FString>(Text.ToString());
	const TSharedRef<TWeakPtr<SEditableTextBox>> WeakTextBox = MakeShared<TWeakPtr<SEditableTextBox>>();
	const TSharedRef<SEditableTextBox> TextBox = SNew(SEditableTextBox)
		.Text(Text)
		.HintText(Hint)
		.OnTextCommitted_Lambda([WeakTextBox, Baseline, bIsWhole, OnCommitted = MoveTemp(OnCommitted)](const FText& NewText,
			ETextCommit::Type CommitType)
		{
			const FString Trimmed = NewText.ToString().TrimStartAndEnd();
			if (CommitType == ETextCommit::OnCleared || Trimmed.Equals(*Baseline, ESearchCase::CaseSensitive))
			{
				return;
			}
			if (!IsNumberText(Trimmed, bIsWhole))
			{
				if (const TSharedPtr<SEditableTextBox> PinnedTextBox = WeakTextBox->Pin())
				{
					PinnedTextBox->SetText(FText::FromString(*Baseline));
				}
				return;
			}
			// A float literal needs its point: 2 is an int to Verse.
			const FString Committed = !bIsWhole && !Trimmed.Contains(TEXT(".")) && !Trimmed.Contains(TEXT("e"), ESearchCase::IgnoreCase)
				? Trimmed + TEXT(".0") : Trimmed;
			const TSharedRef<FString> HeldBaseline = Baseline;
			OnCommitted(Committed);
			*HeldBaseline = Trimmed;
		});
	*WeakTextBox = TextBox;
	return MakeNumberWidth(TextBox);
}

template <typename NumericType>
TSharedRef<SWidget> MakeNumericEntry(NumericType Value, const FVerseNumberPresentation& Presentation, TFunction<void(const FString&)> OnCommitted)
{
	const auto ToNumeric = [](const TOptional<double>& Number, const TOptional<int64>& Whole = TOptional<int64>())
	{
		if (!Number.IsSet())
		{
			return TOptional<NumericType>();
		}
		if constexpr (std::is_integral_v<NumericType>)
		{
			if (Whole.IsSet())
			{
				return TOptional<NumericType>(static_cast<NumericType>(FMath::Clamp<int64>(Whole.GetValue(),
					TNumericLimits<NumericType>::Lowest(), TNumericLimits<NumericType>::Max())));
			}
			// A double at or past the integer type's range is undefined to cast.
			if (Number.GetValue() >= static_cast<double>(TNumericLimits<NumericType>::Max()))
			{
				return TOptional<NumericType>(TNumericLimits<NumericType>::Max());
			}
			if (Number.GetValue() < static_cast<double>(TNumericLimits<NumericType>::Lowest()))
			{
				return TOptional<NumericType>(TNumericLimits<NumericType>::Lowest());
			}
		}
		return TOptional<NumericType>(static_cast<NumericType>(Number.GetValue()));
	};
	const bool bIsSlider = Presentation.Style == FVerseNumberPresentation::EStyle::Slider;
	// Held here while a drag moves it; the cell is rebuilt from the model after the commit.
	const TSharedRef<NumericType> Current = MakeShared<NumericType>(Value);
	// A spin or drag moves the value as a double: an integer past 2^53 is edited as plain text. Typed text commits exactly, and the
	// cell rebuilt after a commit decides again from the new value.
	constexpr double ExactDoubleLimit = 9007199254740992.0;
	const bool bAllowSpin = !std::is_integral_v<NumericType> || FMath::Abs(static_cast<double>(Value)) < ExactDoubleLimit;
	return MakeNumberWidth(SNew(SNumericEntryBox<NumericType>)
		.AllowSpin(bAllowSpin)
		.Value_Lambda([Current]() { return TOptional<NumericType>(*Current); })
		// Shown in full, so leaving the box commits the value it holds rather than one rounded to the default six decimals.
		.MaxFractionalDigits_Lambda([Current]()
		{
			int32 Digits = 6;
			if constexpr (!std::is_integral_v<NumericType>)
			{
				while (Digits < 17 && FCString::Atod(*FString::Printf(TEXT("%.*f"), Digits, static_cast<double>(*Current))) != static_cast<double>(*Current))
				{
					++Digits;
				}
			}
			return TOptional<int32>(Digits);
		})
		.MinValue(ToNumeric(Presentation.MinValue, Presentation.IntMinValue))
		.MaxValue(ToNumeric(Presentation.MaxValue, Presentation.IntMaxValue))
		.MinSliderValue(bIsSlider ? ToNumeric(Presentation.MinValue, Presentation.IntMinValue) : TOptional<NumericType>())
		.MaxSliderValue(bIsSlider ? ToNumeric(Presentation.MaxValue, Presentation.IntMaxValue) : TOptional<NumericType>())
		.Delta(Presentation.Delta.IsSet() ? static_cast<NumericType>(Presentation.Delta.GetValue()) : NumericType(0))
		.SliderExponent(static_cast<float>(Presentation.Exponent.Get(1.0)))
		.OnValueChanged_Lambda([Current](NumericType NewValue) { *Current = NewValue; })
		.OnValueCommitted_Lambda([Value, Current, OnCommitted = MoveTemp(OnCommitted)](NumericType NewValue, ETextCommit::Type)
		{
			*Current = NewValue;
			if (NewValue != Value)
			{
				if constexpr (std::is_integral_v<NumericType>)
				{
					OnCommitted(LexToString(NewValue));
				}
				else
				{
					// SanitizeFloat keeps six decimals; widen to the shortest text that reads back as NewValue.
					FString Text = FString::SanitizeFloat(NewValue);
					for (int32 Digits = 7; Digits <= 17 && FCString::Atod(*Text) != NewValue; ++Digits)
					{
						Text = FString::Printf(TEXT("%.*g"), Digits, NewValue);
					}
					OnCommitted(Text);
				}
			}
		}));
}

TSharedRef<SWidget> MakeNumericEditor(const FString& ValueText, bool bIsInt, const FVerseNumberPresentation& Presentation, const FText& Hint,
	TFunction<void(const FString&)> OnCommitted)
{
	if (Presentation.Style == FVerseNumberPresentation::EStyle::Text)
	{
		return MakeNumberField(FText::AsCultureInvariant(ValueText), Hint, MoveTemp(OnCommitted), bIsInt);
	}
	if (bIsInt)
	{
		int64 Value = 0;
		LexTryParseString(Value, *ValueText);
		return MakeNumericEntry<int64>(Value, Presentation, MoveTemp(OnCommitted));
	}
	double Value = 0.0;
	LexTryParseString(Value, *ValueText);
	return MakeNumericEntry<double>(Value, Presentation, MoveTemp(OnCommitted));
}

TSharedRef<SWidget> MakeArrayEditor(int32 Count, const FString& Name, bool bCanAdd, TFunction<void()> OnAdd, TFunction<void()> OnClear, bool bIsMap)
{
	const FText CountText = bIsMap
		? FText::Format(LOCTEXT("MapCount", "{0} Map {0}|plural(one=element,other=elements)"), Count)
		: FText::Format(LOCTEXT("ArrayCount", "{0} Array {0}|plural(one=element,other=elements)"), Count);
	const TSharedRef<SHorizontalBox> Box = SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
		[
			SNew(STextBlock)
				.Text(CountText)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		];
	if (bCanAdd)
	{
		Box->AddSlot().AutoWidth().VAlign(VAlign_Center)
		[
			MakeIconButton("Icons.PlusCircle", FText::Format(bIsMap ? LOCTEXT("AddEntry", "Add an entry to {0}") : LOCTEXT("AddElement", "Add element to {0}"),
				FText::FromString(Name)), MoveTemp(OnAdd))
		];
	}
	Box->AddSlot().AutoWidth().VAlign(VAlign_Center)
	[
		MakeIconButton("Icons.Delete", FText::Format(LOCTEXT("ClearArray", "Clear {0}"), FText::FromString(Name)), MoveTemp(OnClear))
	];
	return MakeDetailsWidth(Box, ContainerWidth, ContainerWidth);
}

TSharedRef<SWidget> MakeReorderRow(const void* Group, int32 Index, const TSharedRef<SWidget>& Row, TFunction<void(int32 /*From*/, int32 /*To*/)> OnMove)
{
	return SNew(SVerseParameterDragRow, Group, Index, MoveTemp(OnMove))[Row];
}

TSharedRef<SWidget> MakeParameterIndex(int32 Index)
{
	return SNew(SBox).WidthOverride(132.0f).Padding(FMargin(0.0f, 2.0f, 8.0f, 2.0f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(FMargin(0.0f, 0.0f, 4.0f, 0.0f))
			[
				SNew(SImage)
					.AddMetaData<FTagMetaData>(FTagMetaData(TEXT("param:drag")))
					.Image(FAppStyle::GetBrush("Icons.DragHandle"))
					.DesiredSizeOverride(FVector2D(16.0f))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.ToolTipText(LOCTEXT("DragParameter", "Drag to reorder"))
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(STextBlock).Text(FText::AsNumber(Index))
			]
		];
}

FString FindEffectConflict(const TArray<FString>& Stated, const FString& Effect)
{
	// The Verse compiler's mutual exclusions (CSemanticProgram::PopulateEffectDescriptorTable), and suspends with decides (error 3656).
	static const TMultiMap<FString, FString> Exclusions = []()
	{
		TMultiMap<FString, FString> Pairs;
		const auto Exclude = [&Pairs](const TCHAR* A, const TCHAR* B)
		{
			Pairs.Add(A, B);
			Pairs.Add(B, A);
		};
		Exclude(TEXT("transacts"), TEXT("reads"));
		Exclude(TEXT("transacts"), TEXT("writes"));
		Exclude(TEXT("transacts"), TEXT("allocates"));
		Exclude(TEXT("transacts"), TEXT("computes"));
		Exclude(TEXT("transacts"), TEXT("converges"));
		Exclude(TEXT("transacts"), TEXT("varies"));
		Exclude(TEXT("computes"), TEXT("converges"));
		Exclude(TEXT("computes"), TEXT("varies"));
		Exclude(TEXT("converges"), TEXT("varies"));
		Exclude(TEXT("allocates"), TEXT("varies"));
		Exclude(TEXT("suspends"), TEXT("decides"));
		return Pairs;
	}();
	for (const FString& Other : Stated)
	{
		if (Other != Effect && Exclusions.FindPair(Effect, Other) != nullptr)
		{
			return FString::Printf(TEXT("<%s> cannot be stated with <%s>"), *Effect, *Other);
		}
	}
	return FString();
}

TSharedRef<SWidget> MakeFlagsPicker(const FName Tag, const TArray<FVerseClassMemberOption>& Options, const TArray<FString>& Stated,
	TFunction<FString(const TArray<FString>& /*Pending*/, const FString& /*Value*/)> FindConflict, TFunction<void(const TArray<FString>&)> OnChanged)
{
	// The menu stays open while options are ticked; the set is applied once, when it closes, so a rebuild cannot close it midway.
	const TSharedRef<TArray<FString>> Pending = MakeShared<TArray<FString>>(Stated);
	const TSharedRef<TArray<FString>> Applied = MakeShared<TArray<FString>>(Stated);
	const auto Label = [Pending, Options]()
	{
		FString Text;
		for (const FString& Value : *Pending)
		{
			const FVerseClassMemberOption* Option = Options.FindByPredicate([&Value](const FVerseClassMemberOption& Each) { return Each.Value == Value; });
			Text += (Text.IsEmpty() ? TEXT("") : TEXT(" ")) + (Option != nullptr ? Option->Label : Value);
		}
		return Text.IsEmpty() ? LOCTEXT("NoFlags", "None") : FText::FromString(Text);
	};
	const auto Conflict = [FindConflict](const TArray<FString>& Values, const FString& Value) { return FindConflict ? FindConflict(Values, Value) : FString(); };
	const TSharedRef<SComboButton> ComboButton = MakeDetailsCombo(MakeComboText(TAttribute<FText>::CreateLambda(Label)),
		FOnIsOpenChanged::CreateLambda([Applied, Pending, OnChanged](bool bIsOpen)
		{
			if (!bIsOpen && *Pending != *Applied)
			{
				*Applied = *Pending;
				OnChanged(*Pending);
			}
		}));
	ComboButton->AddMetadata(MakeShared<FTagMetaData>(Tag));
	ComboButton->SetOnGetMenuContent(FOnGetContent::CreateLambda([Pending, Options, Conflict]()
	{
		// A row per option as a choice picker's list draws it, a checkbox in place of the highlight.
		const FMargin RowPadding = FAppStyle::Get().GetWidgetStyle<FComboBoxStyle>("ComboBox").MenuRowPadding;
		const TSharedRef<SVerticalBox> List = SNew(SVerticalBox);
		for (const FVerseClassMemberOption& Option : Options)
		{
			const FString Value = Option.Value;
			const FString ToolTip = Option.ToolTip;
			const bool bIsLocked = !Option.bIsEnabled;
			List->AddSlot().AutoHeight().Padding(RowPadding)
			[
				SNew(SCheckBox)
					.ToolTipText_Lambda([Pending, Value, Conflict, ToolTip]()
					{
						const FString Reason = Pending->Contains(Value) ? FString() : Conflict(*Pending, Value);
						return FText::FromString(Reason.IsEmpty() ? ToolTip : Reason);
					})
					.IsEnabled_Lambda([Pending, Value, Conflict, bIsLocked]()
					{
						return !bIsLocked && (Pending->Contains(Value) || Conflict(*Pending, Value).IsEmpty());
					})
					.IsChecked_Lambda([Pending, Value]() { return Pending->Contains(Value) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked; })
					.OnCheckStateChanged_Lambda([Pending, Options, Value](ECheckBoxState)
					{
						const bool bIsChecked = !Pending->Contains(Value);
						// Kept in the options' order, so the face and the source read the same whichever is ticked first.
						TArray<FString> Next;
						for (const FVerseClassMemberOption& Each : Options)
						{
							if (Each.Value == Value ? bIsChecked : Pending->Contains(Each.Value))
							{
								Next.Add(Each.Value);
							}
						}
						for (const FString& Held : *Pending)
						{
							if (!Options.ContainsByPredicate([&Held](const FVerseClassMemberOption& Each) { return Each.Value == Held; }))
							{
								Next.Add(Held);
							}
						}
						*Pending = MoveTemp(Next);
					})
					[
						SNew(STextBlock).Text(FText::FromString(Option.Label)).Font(GetComboFont())
					]
			];
		}
		return StaticCastSharedRef<SWidget>(List);
	}));
	return MakeDetailsWidth(ComboButton, DetailsMinWidth, ComboMaxWidth);
}

TSharedRef<SWidget> MakeEffectsPicker(const TArray<FString>& Stated, TFunction<void(const TArray<FString>&)> OnChanged)
{
	static const TArray<FVerseClassMemberOption> Effects = []()
	{
		TArray<FVerseClassMemberOption> Options;
		for (const TCHAR* Effect : { TEXT("transacts"), TEXT("decides"), TEXT("suspends"), TEXT("computes"), TEXT("reads"), TEXT("writes"), TEXT("allocates") })
		{
			Options.Add({ FString::Printf(TEXT("<%s>"), Effect), Effect });
		}
		return Options;
	}();
	return MakeFlagsPicker(TEXT("effects"), Effects, Stated, &FindEffectConflict, MoveTemp(OnChanged));
}

TSharedRef<SWidget> MakeSection(const FText& Title, const TSharedRef<SWidget>& Body)
{
	return SNew(SExpandableArea)
		.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryTop"))
		.BodyBorderImage(FAppStyle::GetBrush("Brushes.Recessed"))
		.HeaderPadding(FMargin(4.0f, 3.0f))
		.HeaderContent()
		[
			SNew(STextBlock).Text(Title).Font(FCoreStyle::GetDefaultFontStyle("Bold", 9)).OverflowPolicy(ETextOverflowPolicy::Ellipsis)
		]
		.BodyContent()[Body];
}

TSharedPtr<SWidget> MakeDetailTreeRows(const TSharedRef<IDetailTreeNode>& Node, int32 Depth, const TSharedRef<float>& NameColumnFraction, const FString& Filter)
{
	TArray<FString> FilterStrings;
	Node->GetFilterStrings(FilterStrings);
	const bool bMatches = Filter.IsEmpty() || FilterStrings.ContainsByPredicate([&Filter](const FString& String) { return String.Contains(Filter); });

	TArray<TSharedRef<IDetailTreeNode>> Children;
	Node->GetChildren(Children);
	const TSharedRef<SVerticalBox> ChildRows = SNew(SVerticalBox);
	for (const TSharedRef<IDetailTreeNode>& Child : Children)
	{
		if (Child->GetNodeType() == EDetailNodeType::Advanced)
		{
			// The dropdown node draws nothing outside a details view, and only it expands the category's advanced rows: those
			// come after it in the children read regardless of visibility, drawn here under an expander of our own.
			// ponytail: that read also lists advanced rows a customization hides; ask the category for its advanced rows if one shows.
			TArray<TSharedRef<IDetailTreeNode>> AllChildren;
			Node->GetChildren(AllChildren, true);
			const int32 DropdownIndex = AllChildren.IndexOfByPredicate([](const TSharedRef<IDetailTreeNode>& Each) { return Each->GetNodeType() == EDetailNodeType::Advanced; });
			const TSharedRef<SVerticalBox> AdvancedRows = SNew(SVerticalBox);
			for (int32 Index = DropdownIndex + 1; DropdownIndex != INDEX_NONE && Index < AllChildren.Num(); ++Index)
			{
				if (const TSharedPtr<SWidget> AdvancedRow = MakeDetailTreeRows(AllChildren[Index], Depth + 1, NameColumnFraction, bMatches ? FString() : Filter))
				{
					AdvancedRows->AddSlot().AutoHeight()[AdvancedRow.ToSharedRef()];
				}
			}
			if (AdvancedRows->NumSlots() > 0)
			{
				ChildRows->AddSlot().AutoHeight()
				[
					SNew(SExpandableArea)
						.InitiallyCollapsed(Filter.IsEmpty() || bMatches)
						.BorderImage(FStyleDefaults::GetNoBrush())
						.BodyBorderImage(FStyleDefaults::GetNoBrush())
						.HeaderContent()
						[
							SNew(STextBlock).Text(LOCTEXT("AdvancedRows", "Advanced")).Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
								.ColorAndOpacity(FSlateColor::UseSubduedForeground())
						]
						.BodyContent()[AdvancedRows]
				];
			}
			continue;
		}
		if (const TSharedPtr<SWidget> ChildRow = MakeDetailTreeRows(Child, Depth + 1, NameColumnFraction, bMatches ? FString() : Filter))
		{
			ChildRows->AddSlot().AutoHeight()[ChildRow.ToSharedRef()];
		}
	}
	const bool bHasChildren = ChildRows->NumSlots() > 0;
	if (!bMatches && !bHasChildren)
	{
		return nullptr;
	}

	const FNodeWidgets Widgets = Node->CreateNodeWidgets();
	TSharedRef<SWidget> Line = SNullWidget::NullWidget;
	if (Widgets.WholeRowWidget.IsValid())
	{
		Line = Widgets.WholeRowWidget.ToSharedRef();
	}
	else if (Widgets.NameWidget.IsValid() || Widgets.ValueWidget.IsValid())
	{
		// Every row's splitter shares one fraction, so any divider moves the whole column, as in the details panel.
		Line = SNew(SSplitter)
			.Style(FAppStyle::Get(), "DetailsView.Splitter")
			.PhysicalSplitterHandleSize(1.0f)
			.HitDetectionSplitterHandleSize(5.0f)
			+ SSplitter::Slot()
			.Value(TAttribute<float>::CreateLambda([NameColumnFraction]() { return *NameColumnFraction; }))
			.MinSize(60.0f)
			.OnSlotResized_Lambda([NameColumnFraction](float NewValue) { *NameColumnFraction = NewValue; })
			[
				SNew(SBox)
					.Clipping(EWidgetClipping::ClipToBounds)
					.VAlign(VAlign_Center)
					.Padding(FMargin(0.0f, 0.0f, 8.0f, 0.0f))
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(FMargin(0.0f, 0.0f, 4.0f, 0.0f))
						[
							Widgets.EditConditionWidget.IsValid() ? Widgets.EditConditionWidget.ToSharedRef() : SNullWidget::NullWidget
						]
						+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
						[
							Widgets.NameWidget.IsValid() ? Widgets.NameWidget.ToSharedRef() : SNullWidget::NullWidget
						]
					]
			]
			+ SSplitter::Slot()
			.Value(TAttribute<float>::CreateLambda([NameColumnFraction]() { return 1.0f - *NameColumnFraction; }))
			.MinSize(60.0f)
			.OnSlotResized_Lambda([NameColumnFraction](float NewValue) { *NameColumnFraction = 1.0f - NewValue; })
			[
				SNew(SBox)
					.Clipping(EWidgetClipping::ClipToBounds)
					.HAlign(Widgets.ValueWidgetLayoutData.HorizontalAlignment)
					.VAlign(VAlign_Center)
					.Padding(FMargin(8.0f, 0.0f, 0.0f, 0.0f))
					[
						Widgets.ValueWidget.IsValid() ? Widgets.ValueWidget.ToSharedRef() : SNullWidget::NullWidget
					]
			];
	}

	if (!bHasChildren)
	{
		// A row without children keeps the arrow's room, so every name starts where a parent's does.
		return MakeDepthBorder(Depth, true, FMargin(21.0f, 2.0f, 8.0f, 2.0f), Line);
	}

	const TSharedRef<bool> bIsExpanded = MakeShared<bool>(!Node->GetInitiallyCollapsed() || !Filter.IsEmpty());
	return MakeDepthBorder(Depth, false, FMargin(0.0f), SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			MakeDepthBorder(Depth, true, FMargin(2.0f, 2.0f, 8.0f, 2.0f), SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(FMargin(0.0f, 0.0f, 3.0f, 0.0f))
				[
					SNew(SButton)
						.ButtonStyle(FAppStyle::Get(), "NoBorder")
						.ContentPadding(0.0f)
						.IsFocusable(false)
						.OnClicked_Lambda([bIsExpanded]() { *bIsExpanded = !*bIsExpanded; return FReply::Handled(); })
						[
							SNew(SImage)
								.Image_Lambda([bIsExpanded]() { return FAppStyle::GetBrush(*bIsExpanded ? "TreeArrow_Expanded" : "TreeArrow_Collapsed"); })
								.ColorAndOpacity(FSlateColor::UseForeground())
						]
				]
				+ SHorizontalBox::Slot().FillWidth(1.0f)[Line])
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(FMargin(16.0f, 0.0f, 0.0f, 0.0f))
		[
			SNew(SBox)
				.Visibility_Lambda([bIsExpanded]() { return *bIsExpanded ? EVisibility::Visible : EVisibility::Collapsed; })
				[
					ChildRows
				]
		]);
}

} // namespace UE::VerseMembersWidgets

#undef LOCTEXT_NAMESPACE
