// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UICatalog.h"

#include "A2UIBars.h"
#include "A2UIDataComponents.h"
#include "A2UIDataModel.h"
#include "A2UISyntax.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Containers/Ticker.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Fonts/SlateFontInfo.h"
#include "Framework/Application/SlateApplication.h"
#include "InputCoreTypes.h"
#include "Internationalization/Text.h"
#include "Layout/Margin.h"
#include "SA2UISurface.h"
#include "SPositiveActionButton.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Colors/SColorPicker.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/Input/SMenuAnchor.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Input/SSlider.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/SMultiLineEditableText.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "A2UIBasicComponents"

namespace UE::A2UI
{

static const FMargin ChildPadding(2.0f);

static FSlateColor ParseColor(const FString& ColorName, const FSlateColor& Default)
{
	if (ColorName == TEXT("subdued"))
	{
		return FSlateColor::UseSubduedForeground();
	}
	if (ColorName == TEXT("foreground"))
	{
		return FSlateColor::UseForeground();
	}
	if (ColorName == TEXT("accentBlue"))
	{
		return FStyleColors::AccentBlue;
	}
	if (ColorName == TEXT("accentYellow"))
	{
		return FStyleColors::AccentYellow;
	}
	if (ColorName == TEXT("warning"))
	{
		return FStyleColors::Warning;
	}
	if (ColorName == TEXT("error"))
	{
		return FStyleColors::Error;
	}
	if (ColorName == TEXT("recessed"))
	{
		return FStyleColors::Recessed;
	}
	if (ColorName.StartsWith(TEXT("#")))
	{
		return FLinearColor(FColor::FromHex(ColorName));
	}
	return Default;
}

using FVerseTokenStyles = TArray<TPair<const TCHAR*, FTextBlockStyle*>, TFixedAllocator<21>>;

static FVerseTokenStyles GetVerseTokenStyles(FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle& Style)
{
	return {
		{ TEXT("Normal"), &Style.NormalTextStyle },
		{ TEXT("LineComment"), &Style.LineCommentTextStyle },
		{ TEXT("BlockComment"), &Style.BlockCommentTextStyle },
		{ TEXT("Path"), &Style.PathTextStyle },
		{ TEXT("DeclarationKeyword"), &Style.DeclarationKeywordTextStyle },
		{ TEXT("ControlKeyword"), &Style.ControlKeywordTextStyle },
		{ TEXT("LogicalOperator"), &Style.LogicalOperatorTextStyle },
		{ TEXT("Type"), &Style.TypeKeywordTextStyle },
		{ TEXT("Definition"), &Style.DefinitionTextStyle },
		{ TEXT("Variable"), &Style.VariableTextStyle },
		{ TEXT("Punctuation"), &Style.PunctuationTextStyle },
		{ TEXT("Number"), &Style.NumberTextStyle },
		{ TEXT("Character"), &Style.CharacterTextStyle },
		{ TEXT("Unit"), &Style.UnitTextStyle },
		{ TEXT("String"), &Style.StringTextStyle },
		{ TEXT("Escape"), &Style.EscapeTextStyle },
		{ TEXT("Invalid"), &Style.InvalidTextStyle },
		{ TEXT("Brace"), &Style.BraceTextStyle },
		{ TEXT("Bracket"), &Style.BracketTextStyle },
		{ TEXT("Parenthesis"), &Style.ParenthesisTextStyle },
		{ TEXT("Operator"), &Style.OperatorTextStyle },
	};
}

FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle MakeVerseSyntaxTextStyle(const FJsonObject* Colors)
{
	FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle Style = FVerseSyntaxHighlighterMarshaller::GetDefaultSyntaxTextStyle();
	if (Colors != nullptr)
	{
		for (const TPair<const TCHAR*, FTextBlockStyle*>& Token : GetVerseTokenStyles(Style))
		{
			FString Color;
			if (Colors->TryGetStringField(Token.Key, Color))
			{
				Token.Value->SetColorAndOpacity(ParseColor(Color, Token.Value->ColorAndOpacity));
			}
		}
	}
	return Style;
}

// Null, so the text stays plain, for a syntax other than verse.
static TSharedPtr<ITextLayoutMarshaller> MakeSyntaxMarshaller(const FA2UIBuildContext& Context)
{
	if (Context.GetString(TEXT("syntax")) != TEXT("verse"))
	{
		return nullptr;
	}

	const TSharedPtr<FJsonValue> Colors = Context.ResolveProperty(TEXT("syntaxColors"));
	const TSharedPtr<FJsonObject>* ColorObject = nullptr;
	FVerseSyntaxHighlighterMarshaller::FSyntaxTextStyle Style = MakeVerseSyntaxTextStyle(Colors.IsValid() && Colors->TryGetObject(ColorObject) ? ColorObject->Get() : nullptr);
	if (Context.HasProperty(TEXT("font")) || Context.HasProperty(TEXT("fontSize")))
	{
		const FSlateFontInfo Font = Context.GetFont(Style.NormalTextStyle.Font);
		for (const TPair<const TCHAR*, FTextBlockStyle*>& Token : GetVerseTokenStyles(Style))
		{
			Token.Value->SetFont(Font);
		}
	}
	return FVerseSyntaxHighlighterMarshaller::Create(Style);
}

static FMargin ReadMargin(const FA2UIBuildContext& Context, const TCHAR* Property, const FMargin& Default)
{
	const TSharedPtr<FJsonValue> Value = Context.ResolveProperty(Property);
	double Uniform = 0.0;
	if (Value.IsValid() && Value->TryGetNumber(Uniform))
	{
		return FMargin(static_cast<float>(Uniform));
	}

	const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
	if (Value.IsValid() && Value->TryGetArray(Values))
	{
		TArray<float> Numbers;
		for (const TSharedPtr<FJsonValue>& Number : *Values)
		{
			Numbers.Add(Number.IsValid() ? static_cast<float>(Number->AsNumber()) : 0.0f);
		}
		if (Numbers.Num() == 2)
		{
			return FMargin(Numbers[0], Numbers[1]);
		}
		if (Numbers.Num() == 4)
		{
			return FMargin(Numbers[0], Numbers[1], Numbers[2], Numbers[3]);
		}
	}
	return Default;
}

static bool HasOpenMenu(const TSharedRef<SWidget>& Widget)
{
	static const FName ComboButtonType("SComboButton");
	static const FName MenuAnchorType("SMenuAnchor");
	if ((Widget->GetType() == ComboButtonType || Widget->GetType() == MenuAnchorType) && StaticCastSharedRef<SMenuAnchor>(Widget)->IsOpen())
	{
		return true;
	}

	FChildren* Children = Widget->GetChildren();
	for (int32 Index = 0; Children != nullptr && Index < Children->Num(); ++Index)
	{
		if (HasOpenMenu(Children->GetChildAt(Index)))
		{
			return true;
		}
	}
	return false;
}

class SA2UIHoverBox : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SA2UIHoverBox) {}
		SLATE_DEFAULT_SLOT(FArguments, Content)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs, const FA2UIBuildContext& InContext)
	{
		Context = MakeUnique<FA2UIBuildContext>(InContext);
		SetVisibility(EVisibility::Visible);
		SetCanTick(false);
		ChildSlot
		[
			InArgs._Content.Widget
		];
	}

	virtual void OnMouseEnter(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
	{
		SCompoundWidget::OnMouseEnter(MyGeometry, MouseEvent);
		bClearPending = false;
		SetCanTick(false);
		FString Path;
		if (FindHover(Path))
		{
			Context->Surface.SetModelValue(Path, GetHoverValue());
		}
	}

	virtual void OnMouseLeave(const FPointerEvent& MouseEvent) override
	{
		SCompoundWidget::OnMouseLeave(MouseEvent);
		if (HasOpenMenu(SharedThis(this)))
		{
			bClearPending = true;
			SetCanTick(true);
			return;
		}
		Clear();
	}

	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override
	{
		SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
		if (bClearPending && !IsHovered() && !HasOpenMenu(SharedThis(this)))
		{
			Clear();
		}
	}

private:
	bool FindHover(FString& OutPath) const
	{
		const TSharedPtr<FJsonObject>* Hover = nullptr;
		FString Path;
		if (!Context->Component->TryGetObjectField(TEXT("hover"), Hover) || !(*Hover)->TryGetStringField(TEXT("path"), Path))
		{
			return false;
		}
		OutPath = FA2UIDataModel::JoinPath(Context->ScopePath, Path);
		return true;
	}

	TSharedPtr<FJsonValue> GetHoverValue() const
	{
		const TSharedPtr<FJsonObject>* Hover = nullptr;
		Context->Component->TryGetObjectField(TEXT("hover"), Hover);
		return Hover != nullptr ? Context->Model->ResolveProperty((*Hover)->TryGetField(TEXT("value")), Context->ScopePath) : nullptr;
	}

	void Clear()
	{
		bClearPending = false;
		SetCanTick(false);
		FString Path;
		const TSharedPtr<FJsonValue> Mine = GetHoverValue();
		const TSharedPtr<FJsonValue> Current = FindHover(Path) ? Context->Model->Resolve(Path) : nullptr;
		if (Mine.IsValid() && Current.IsValid() && FJsonValue::CompareEqual(*Mine, *Current))
		{
			Context->Surface.SetModelValue(Path, MakeShared<FJsonValueString>(FString()));
		}
	}

	TUniquePtr<FA2UIBuildContext> Context;
	bool bClearPending = false;
};

static EVerticalAlignment VerticalAlignmentOf(const FString& Align, EVerticalAlignment Default)
{
	if (Align == TEXT("start"))
	{
		return VAlign_Top;
	}
	if (Align == TEXT("center"))
	{
		return VAlign_Center;
	}
	if (Align == TEXT("end"))
	{
		return VAlign_Bottom;
	}
	if (Align == TEXT("stretch"))
	{
		return VAlign_Fill;
	}
	return Default;
}

static EHorizontalAlignment HorizontalAlignmentOf(const FString& Align, EHorizontalAlignment Default)
{
	if (Align == TEXT("start"))
	{
		return HAlign_Left;
	}
	if (Align == TEXT("center"))
	{
		return HAlign_Center;
	}
	if (Align == TEXT("end"))
	{
		return HAlign_Right;
	}
	if (Align == TEXT("stretch"))
	{
		return HAlign_Fill;
	}
	return Default;
}

static TSharedRef<SWidget> MakeRow(const FA2UIBuildContext& Context)
{
	const TArray<TSharedRef<FJsonObject>> ChildComponents = Context.GetChildComponents(TEXT("children"));
	TArray<TSharedRef<SWidget>> Children;
	Context.BuildChildren(TEXT("children"), Children);

	const FString Justify = Context.GetString(TEXT("justify"), TEXT("start"));
	const EVerticalAlignment VAlign = VerticalAlignmentOf(Context.GetString(TEXT("align")), VAlign_Center);
	const FMargin Spacing(static_cast<float>(Context.GetNumber(TEXT("spacing"), ChildPadding.Left)));
	bool bAnyWeight = false;
	for (const TSharedRef<FJsonObject>& Child : ChildComponents)
	{
		bAnyWeight |= Child->HasField(TEXT("weight"));
	}

	const TSharedRef<SHorizontalBox> Box = SNew(SHorizontalBox);
	const bool bFillBefore = !bAnyWeight && (Justify == TEXT("end") || Justify == TEXT("center") || Justify == TEXT("spaceAround") || Justify == TEXT("spaceEvenly"));
	const bool bFillBetween = !bAnyWeight && (Justify == TEXT("spaceBetween") || Justify == TEXT("spaceAround") || Justify == TEXT("spaceEvenly"));
	const bool bFillAfter = !bAnyWeight && (Justify == TEXT("center") || Justify == TEXT("spaceAround") || Justify == TEXT("spaceEvenly"));
	if (bFillBefore)
	{
		Box->AddSlot().FillWidth(1.0f)[SNullWidget::NullWidget];
	}
	for (int32 Index = 0; Index < Children.Num(); ++Index)
	{
		if (Index > 0 && bFillBetween)
		{
			Box->AddSlot().FillWidth(1.0f)[SNullWidget::NullWidget];
		}

		double Weight = 0.0;
		FString AlignSelf;
		if (ChildComponents.IsValidIndex(Index))
		{
			ChildComponents[Index]->TryGetNumberField(TEXT("weight"), Weight);
			ChildComponents[Index]->TryGetStringField(TEXT("alignSelf"), AlignSelf);
		}

		const EVerticalAlignment ChildVAlign = VerticalAlignmentOf(AlignSelf, VAlign);
		if (Weight > 0.0)
		{
			Box->AddSlot().Padding(Spacing).VAlign(ChildVAlign).FillWidth(static_cast<float>(Weight))[Children[Index]];
		}
		else
		{
			Box->AddSlot().Padding(Spacing).VAlign(ChildVAlign).AutoWidth()[Children[Index]];
		}
	}
	if (bFillAfter)
	{
		Box->AddSlot().FillWidth(1.0f)[SNullWidget::NullWidget];
	}

	return Box;
}

static TSharedRef<SWidget> MakeColumn(const FA2UIBuildContext& Context)
{
	const TArray<TSharedRef<FJsonObject>> ChildComponents = Context.GetChildComponents(TEXT("children"));
	TArray<TSharedRef<SWidget>> Children;
	Context.BuildChildren(TEXT("children"), Children);

	const EHorizontalAlignment HAlign = HorizontalAlignmentOf(Context.GetString(TEXT("align")), HAlign_Fill);
	const FMargin Spacing(static_cast<float>(Context.GetNumber(TEXT("spacing"), ChildPadding.Left)));
	const TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	if (Children.IsEmpty())
	{
		return Box;
	}
	for (int32 Index = 0; Index < Children.Num(); ++Index)
	{
		double Weight = 0.0;
		if (ChildComponents.IsValidIndex(Index))
		{
			ChildComponents[Index]->TryGetNumberField(TEXT("weight"), Weight);
		}

		if (Weight > 0.0)
		{
			Box->AddSlot().Padding(Spacing).HAlign(HAlign).FillHeight(static_cast<float>(Weight))[Children[Index]];
		}
		else
		{
			Box->AddSlot().Padding(Spacing).HAlign(HAlign).AutoHeight()[Children[Index]];
		}
	}

	return Box;
}

static TSharedRef<SWidget> MakeText(const FA2UIBuildContext& Context)
{
	const FString Variant = Context.GetString(TEXT("variant"), TEXT("body"));
	FSlateFontInfo Font = FAppStyle::Get().GetFontStyle("NormalFont");
	FSlateColor Color = FSlateColor::UseForeground();
	if (Variant == TEXT("h1"))
	{
		Font = FCoreStyle::GetDefaultFontStyle("Bold", 18);
	}
	else if (Variant == TEXT("h2"))
	{
		Font = FCoreStyle::GetDefaultFontStyle("Bold", 16);
	}
	else if (Variant == TEXT("h3"))
	{
		Font = FCoreStyle::GetDefaultFontStyle("Bold", 14);
	}
	else if (Variant == TEXT("h4"))
	{
		Font = FCoreStyle::GetDefaultFontStyle("Bold", 12);
	}
	else if (Variant == TEXT("h5"))
	{
		Font = FCoreStyle::GetDefaultFontStyle("Bold", 10);
	}
	else if (Variant == TEXT("caption"))
	{
		Font = FCoreStyle::GetDefaultFontStyle("Regular", 9);
		Color = FSlateColor(FStyleColors::Foreground.GetSpecifiedColor() * FLinearColor(1.0f, 1.0f, 1.0f, 0.7f));
	}

	Color = ParseColor(Context.GetString(TEXT("color")), Color);

	const bool bWrap = Context.GetBool(TEXT("wrap"), true);
	const TSharedRef<STextBlock> Text = SNew(STextBlock)
		.Text(Context.TextAttribute(TEXT("text")))
		.Font(Context.GetFont(Font))
		.ColorAndOpacity(Color)
		.AutoWrapText(bWrap)
		.OverflowPolicy(bWrap ? ETextOverflowPolicy::Clip : ETextOverflowPolicy::Ellipsis);
	if (Context.HasProperty(TEXT("tooltip")))
	{
		Text->SetToolTipText(Context.TextAttribute(TEXT("tooltip")));
	}
	if (!Context.HasProperty(TEXT("action")))
	{
		return Text;
	}

	// With an action, the text is a hyperlink in the text's own font, firing it on click; link: false draws it plain.
	FTextBlockStyle LinkTextStyle = FCoreStyle::Get().GetWidgetStyle<FHyperlinkStyle>("Hyperlink").TextStyle;
	LinkTextStyle.SetFont(Context.GetFont(Font));
	LinkTextStyle.SetColorAndOpacity(Context.HasProperty(TEXT("color")) ? Color : FSlateColor(FStyleColors::AccentBlue));
	const TSharedRef<SHyperlink> Link = SNew(SHyperlink)
		.Text(Context.TextAttribute(TEXT("text")))
		.TextStyle(&LinkTextStyle)
		.OverflowPolicy(bWrap ? ETextOverflowPolicy::Clip : ETextOverflowPolicy::Ellipsis)
		.OnNavigate_Lambda([Context]()
		{
			Context.FireAction(TEXT("action"));
		});
	if (Context.HasProperty(TEXT("tooltip")))
	{
		Link->SetToolTipText(Context.TextAttribute(TEXT("tooltip")));
	}
	if (!Context.HasProperty(TEXT("link")))
	{
		return Link;
	}

	const TAttribute<bool> bIsLink = Context.BoolAttribute(TEXT("link"), true);
	return SNew(SWidgetSwitcher)
		.WidgetIndex_Lambda([bIsLink]()
		{
			return bIsLink.Get() ? 0 : 1;
		})
		+ SWidgetSwitcher::Slot()[Link]
		+ SWidgetSwitcher::Slot()[Text];
}

static TSharedRef<SWidget> MakeList(const FA2UIBuildContext& Context)
{
	TArray<TSharedRef<SWidget>> Children;
	Context.BuildChildren(TEXT("children"), Children);

	const TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	for (const TSharedRef<SWidget>& Child : Children)
	{
		Box->AddSlot().AutoHeight()[Child];
	}

	return Box;
}

static TSharedRef<SWidget> MakeCard(const FA2UIBuildContext& Context)
{
	const FString Child = Context.GetString(TEXT("child"));
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(8.0f)
		[
			Child.IsEmpty() ? SNullWidget::NullWidget : Context.BuildChild(Child)
		];
}

static TSharedRef<SWidget> MakeDivider(const FA2UIBuildContext& Context)
{
	return SNew(SSeparator)
		.Orientation(Context.GetString(TEXT("orientation")) == TEXT("vertical") ? Orient_Vertical : Orient_Horizontal)
		.Thickness(static_cast<float>(Context.GetNumber(TEXT("thickness"), 1.0)))
		.ColorAndOpacity(ParseColor(Context.GetString(TEXT("color")), FLinearColor::White));
}

static TSharedRef<SWidget> MakeBox(const FA2UIBuildContext& Context)
{
	const FString Child = Context.GetString(TEXT("child"));
	const FSlateBrush* Background = FindIconBrush(Context.GetString(TEXT("background")));
	const TSharedRef<SBorder> Border = SNew(SBorder)
		.BorderImage(Background != nullptr ? Background : FAppStyle::GetBrush("NoBorder"))
		.BorderBackgroundColor(ParseColor(Context.GetString(TEXT("color")), FLinearColor::White))
		.Padding(ReadMargin(Context, TEXT("padding"), FMargin(0.0f)))
		.HAlign(HorizontalAlignmentOf(Context.GetString(TEXT("align")), HAlign_Fill))
		.VAlign(VerticalAlignmentOf(Context.GetString(TEXT("valign")), VAlign_Fill))
		[
			Child.IsEmpty() ? SNullWidget::NullWidget : Context.BuildChild(Child)
		];
	if (Context.HasProperty(TEXT("fill")))
	{
		const TSharedRef<FSlateRoundedBoxBrush> FillBrush = MakeShared<FSlateRoundedBoxBrush>(FLinearColor::White, static_cast<float>(Context.GetNumber(TEXT("cornerRadius"), 0.0)));
		const TAttribute<FString> Fill = Context.StringAttribute(TEXT("fill"));
		Border->SetBorderImage(TAttribute<const FSlateBrush*>::CreateLambda([FillBrush]()
		{
			return &FillBrush.Get();
		}));
		Border->SetBorderBackgroundColor(TAttribute<FSlateColor>::CreateLambda([Fill]()
		{
			return ParseColor(Fill.Get(), FLinearColor::White);
		}));
	}
	TSharedRef<SWidget> Result = Border;

	if (Context.HasProperty(TEXT("width")) || Context.HasProperty(TEXT("height")) || Context.HasProperty(TEXT("minWidth")) || Context.GetBool(TEXT("clip"), false))
	{
		const TSharedRef<SBox> Sized = SNew(SBox)
			.Clipping(Context.GetBool(TEXT("clip"), false) ? EWidgetClipping::ClipToBounds : EWidgetClipping::Inherit)
			[
				Result
			];
		if (Context.HasProperty(TEXT("width")))
		{
			Sized->SetWidthOverride(static_cast<float>(Context.GetNumber(TEXT("width"), 0.0)));
		}
		if (Context.HasProperty(TEXT("height")))
		{
			Sized->SetHeightOverride(static_cast<float>(Context.GetNumber(TEXT("height"), 0.0)));
		}
		if (Context.HasProperty(TEXT("minWidth")))
		{
			Sized->SetMinDesiredWidth(static_cast<float>(Context.GetNumber(TEXT("minWidth"), 0.0)));
		}
		Result = Sized;
	}

	if (Context.HasProperty(TEXT("hover")))
	{
		Result = SNew(SA2UIHoverBox, Context)[Result];
	}
	return Result;
}

static TSharedRef<SWidget> MakeCollapsible(const FA2UIBuildContext& Context)
{
	const FString HeaderId = Context.GetString(TEXT("header"));
	const TSharedRef<SWidget> Header = HeaderId.IsEmpty() ? SNullWidget::NullWidget : Context.BuildChild(HeaderId);
	TArray<TSharedRef<SWidget>> Children;
	Context.BuildChildren(TEXT("children"), Children);
	if (Children.IsEmpty() && !Context.GetBool(TEXT("showEmpty"), false))
	{
		return Header;
	}
	const FSlateBrush* Background = FindIconBrush(Context.GetString(TEXT("background")));

	const TSharedRef<SVerticalBox> Body = SNew(SVerticalBox);
	for (const TSharedRef<SWidget>& Child : Children)
	{
		Body->AddSlot().AutoHeight()[Child];
	}

	SA2UISurface* Surface = &Context.Surface;
	const FString Id = Context.GetId();
	const FString ScopePath = Context.ScopePath;
	return SNew(SExpandableArea)
		.InitiallyCollapsed(!Surface->FindOrAddExpandedState(Id, ScopePath, Context.GetBool(TEXT("expanded"), false)))
		.BorderImage(Background != nullptr ? Background : FAppStyle::GetBrush("NoBorder"))
		.BodyBorderImage(FAppStyle::GetBrush("NoBorder"))
		.HeaderPadding(ReadMargin(Context, TEXT("headerPadding"), FMargin(0.0f)))
		.Padding(FMargin(static_cast<float>(Context.GetNumber(TEXT("indent"), 16.0)), 0.0f, 0.0f, 0.0f))
		.OnAreaExpansionChanged_Lambda([Surface, Id, ScopePath](bool bIsExpanded)
		{
			Surface->FindOrAddExpandedState(Id, ScopePath, bIsExpanded) = bIsExpanded;
		})
		.HeaderContent()
		[
			Header
		]
		.BodyContent()
		[
			Body
		];
}

static TSharedRef<SWidget> MakeSwitch(const FA2UIBuildContext& Context)
{
	const FString Value = Context.GetString(TEXT("value"));
	const TSharedPtr<FJsonObject>* Cases = nullptr;
	FString ChildId;
	if (!Context.Component->TryGetObjectField(TEXT("cases"), Cases) || !(*Cases)->TryGetStringField(Value, ChildId))
	{
		ChildId = Context.GetString(TEXT("default"));
	}
	return ChildId.IsEmpty() ? SNullWidget::NullWidget : Context.BuildChild(ChildId);
}

// A click may write a model value on its own, with no action behind it: client state such as opening a pane.
FReply RunClickAction(const FA2UIBuildContext& Context)
{
	const TSharedPtr<FJsonValue> SetValue = Context.Component->TryGetField(TEXT("set"));
	TArray<TSharedPtr<FJsonValue>> Sets;
	const TArray<TSharedPtr<FJsonValue>>* SetList = nullptr;
	if (SetValue.IsValid() && SetValue->TryGetArray(SetList))
	{
		Sets = *SetList;
	}
	else if (SetValue.IsValid())
	{
		Sets.Add(SetValue);
	}

	for (const TSharedPtr<FJsonValue>& Entry : Sets)
	{
		const TSharedPtr<FJsonObject>* Set = nullptr;
		FString Path;
		if (Entry.IsValid() && Entry->TryGetObject(Set) && (*Set)->TryGetStringField(TEXT("path"), Path))
		{
			Context.Surface.SetModelValue(FA2UIDataModel::JoinPath(Context.ScopePath, Path), Context.Model->ResolveProperty((*Set)->TryGetField(TEXT("value")), Context.ScopePath));
		}
	}
	Context.FireAction(TEXT("action"));
	return FReply::Handled();
}

static TSharedRef<SWidget> MakeIcon(const FA2UIBuildContext& Context, const TCHAR* FallbackBrush)
{
	const TAttribute<FString> Icon = Context.StringAttribute(TEXT("icon"));
	const double IconSize = Context.GetNumber(TEXT("iconSize"), 0.0);
	return SNew(SImage)
		.Image_Lambda([Icon, FallbackBrush]()
		{
			const FSlateBrush* Brush = FindIconBrush(Icon.Get());
			return Brush != nullptr ? Brush : FAppStyle::GetBrush(FallbackBrush);
		})
		.DesiredSizeOverride(IconSize > 0.0 ? TOptional<FVector2D>(FVector2D(IconSize)) : TOptional<FVector2D>())
		.ColorAndOpacity(FSlateColor::UseForeground());
}

static TSharedRef<SWidget> MakeImage(const FA2UIBuildContext& Context)
{
	return MakeIcon(Context, TEXT("NoBorder"));
}

static TSharedRef<SWidget> MakeButton(const FA2UIBuildContext& Context)
{
	const FString Variant = Context.GetString(TEXT("variant"), TEXT("default"));
	const FString Child = Context.GetString(TEXT("child"));
	const bool bHasIcon = Context.HasProperty(TEXT("icon"));
	const bool bHasLabel = Context.HasProperty(TEXT("label"));
	const TAttribute<bool> Enabled = Context.BoolAttribute(TEXT("enabled"), true);
	const auto OnClicked = [Context]()
	{
		return RunClickAction(Context);
	};

	if (Variant == TEXT("positive"))
	{
		const FSlateBrush* Icon = FindIconBrush(Context.GetString(TEXT("icon")));
		return SNew(SPositiveActionButton)
			.Text(Context.TextAttribute(TEXT("label")))
			.Icon(Icon != nullptr ? Icon : FAppStyle::GetBrush("Icons.Plus"))
			.IsEnabled(Enabled)
			.OnClicked_Lambda(OnClicked);
	}

	TSharedRef<SWidget> Content = SNullWidget::NullWidget;
	if (!Child.IsEmpty())
	{
		Content = Context.BuildChild(Child);
	}
	else
	{
		const TSharedRef<SHorizontalBox> Parts = SNew(SHorizontalBox);
		if (bHasIcon)
		{
			Parts->AddSlot().AutoWidth().VAlign(VAlign_Center)
			[
				MakeIcon(Context, TEXT("Icons.Help"))
			];
		}
		if (bHasLabel)
		{
			Parts->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(bHasIcon ? 4.0f : 0.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(STextBlock).Text(Context.TextAttribute(TEXT("label")))
			];
		}
		Content = Parts;
	}

	const FName StyleName = Variant == TEXT("primary") ? FName("PrimaryButton") : Variant == TEXT("borderless") ? FName("SimpleButton") : FName("Button");
	const TSharedRef<SButton> Button = SNew(SButton)
		.ButtonStyle(FAppStyle::Get(), StyleName)
		.ContentPadding(Variant == TEXT("borderless") ? FMargin(2.0f) : FMargin(4.0f, 2.0f))
		.IsEnabled(Enabled)
		.OnClicked_Lambda(OnClicked)
		[
			Content
		];
	if (Context.HasProperty(TEXT("tooltip")))
	{
		Button->SetToolTipText(Context.TextAttribute(TEXT("tooltip")));
	}
	return Button;
}

static TSharedRef<SWidget> MakeShortcut(const FA2UIBuildContext& Context)
{
	TArray<FString> Parts;
	Context.GetString(TEXT("key")).ParseIntoArray(Parts, TEXT("+"), true);
	if (!Parts.IsEmpty())
	{
		const FKey Key(*Parts.Pop().TrimStartAndEnd());
		bool bShift = false;
		bool bCtrl = false;
		bool bAlt = false;
		bool bCmd = false;
		for (const FString& Part : Parts)
		{
			const FString Modifier = Part.TrimStartAndEnd();
			bShift |= Modifier == TEXT("Shift");
			bCtrl |= Modifier == TEXT("Ctrl") || Modifier == TEXT("Control");
			bAlt |= Modifier == TEXT("Alt");
			bCmd |= Modifier == TEXT("Cmd") || Modifier == TEXT("Command");
		}
		if (Key.IsValid())
		{
			Context.Surface.RegisterShortcut(FInputChord(Key, bShift, bCtrl, bAlt, bCmd), Context.Component, Context.ScopePath);
		}
	}
	return SNullWidget::NullWidget;
}

static TSharedRef<SWidget> MakeMenu(const FA2UIBuildContext& Context)
{
	const TArray<TSharedRef<FJsonObject>> Items = Context.GetChildComponents(TEXT("children"));
	const TSharedRef<SComboButton> ComboButton = SNew(SComboButton)
		.ButtonStyle(FAppStyle::Get(), "SimpleButton")
		.HasDownArrow(false)
		.ContentPadding(FMargin(2.0f))
		.ButtonContent()
		[
			MakeIcon(Context, TEXT("Icons.EllipsisVerticalNarrow"))
		];
	if (Context.HasProperty(TEXT("tooltip")))
	{
		ComboButton->SetToolTipText(Context.TextAttribute(TEXT("tooltip")));
	}

	const TWeakPtr<SComboButton> WeakComboButton = ComboButton;
	ComboButton->SetOnGetMenuContent(FOnGetContent::CreateLambda([Context, Items, WeakComboButton]()
	{
		const TSharedRef<SVerticalBox> Entries = SNew(SVerticalBox);
		for (const TSharedRef<FJsonObject>& Item : Items)
		{
			const FA2UIBuildContext ItemContext{ Item, Context.ScopePath, Context.Model, Context.Surface };
			const TAttribute<bool> Visible = ItemContext.BoolAttribute(TEXT("visible"), true);
			const FString ItemType = Item->GetStringField(TEXT("component"));
			if (ItemType == TEXT("Text"))
			{
				Entries->AddSlot().AutoHeight().Padding(6.0f, 4.0f, 6.0f, 2.0f)
				[
					SNew(STextBlock)
						.Text(ItemContext.TextAttribute(TEXT("text")))
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 8))
						.ColorAndOpacity(FSlateColor::UseSubduedForeground())
						.Visibility_Lambda([Visible]()
						{
							return Visible.Get() ? EVisibility::Visible : EVisibility::Collapsed;
						})
				];
				continue;
			}
			if (ItemType == TEXT("Divider"))
			{
				Entries->AddSlot().AutoHeight().Padding(0.0f, 2.0f)
				[
					SNew(SSeparator)
						.Thickness(1.0f)
						.Visibility_Lambda([Visible]()
						{
							return Visible.Get() ? EVisibility::Visible : EVisibility::Collapsed;
						})
				];
				continue;
			}
			Entries->AddSlot().AutoHeight()
			[
				SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.HAlign(HAlign_Left)
					.Visibility_Lambda([Visible]()
					{
						return Visible.Get() ? EVisibility::Visible : EVisibility::Collapsed;
					})
					.IsEnabled(ItemContext.GetBool(TEXT("enabled"), true))
					.OnClicked_Lambda([ItemContext, WeakComboButton]()
					{
						if (const TSharedPtr<SComboButton> Pinned = WeakComboButton.Pin())
						{
							Pinned->SetIsOpen(false);
						}
						return RunClickAction(ItemContext);
					})
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 6.0f, 0.0f)
						[
							MakeIcon(ItemContext, TEXT("NoBorder"))
						]
						+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
						[
							SNew(STextBlock).Text(ItemContext.TextAttribute(TEXT("label")))
						]
					]
			];
		}
		return StaticCastSharedRef<SWidget>(SNew(SBorder).BorderImage(FAppStyle::GetBrush("Menu.Background")).Padding(4.0f)[Entries]);
	}));
	return ComboButton;
}

static TSharedRef<SWidget> WithLabel(const FA2UIBuildContext& Context, const TSharedRef<SWidget>& Editor)
{
	if (!Context.HasProperty(TEXT("label")))
	{
		return Editor;
	}

	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 0.0f, 0.0f, 2.0f)
		[
			SNew(STextBlock)
				.Text(Context.TextAttribute(TEXT("label")))
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			Editor
		];
}

static TSharedPtr<FJsonValue> MakeFieldValue(const FString& Variant, const FText& Text)
{
	double Number = 0.0;
	if (Variant == TEXT("number") && LexTryParseString(Number, *Text.ToString()))
	{
		return MakeShared<FJsonValueNumber>(Number);
	}

	return MakeShared<FJsonValueString>(Text.ToString());
}

static TSharedRef<SWidget> MakeTextField(const FA2UIBuildContext& Context)
{
	const FString Variant = Context.GetString(TEXT("variant"), TEXT("shortText"));
	const TAttribute<FText> Value = Context.TextAttribute(TEXT("value"));
	const bool bActOnAnyCommit = Context.GetString(TEXT("actionOn"), TEXT("enter")) == TEXT("commit");
	const auto Commit = [Context, Variant, bActOnAnyCommit](const FText& Text, ETextCommit::Type CommitType)
	{
		if (CommitType == ETextCommit::OnCleared)
		{
			return;
		}

		const FString Previous = Context.GetString(TEXT("value"));
		Context.SetProperty(TEXT("value"), MakeFieldValue(Variant, Text));
		if ((bActOnAnyCommit || CommitType == ETextCommit::OnEnter) && Text.ToString() != Previous)
		{
			Context.FireAction(TEXT("action"));
		}
	};

	if (Variant == TEXT("longText"))
	{
		// Left unset without a font property, so the box keeps its style's font.
		TAttribute<FSlateFontInfo> Font;
		if (Context.HasProperty(TEXT("font")) || Context.HasProperty(TEXT("fontSize")))
		{
			Font = Context.GetFont(FAppStyle::Get().GetFontStyle("NormalFont"));
		}
		return WithLabel(Context, SNew(SMultiLineEditableTextBox)
			.Text(Value)
			.Font(Font)
			.Marshaller(MakeSyntaxMarshaller(Context))
			.IsReadOnly(Context.GetBool(TEXT("readOnly"), false))
			.AutoWrapText(Context.GetBool(TEXT("wrap"), true))
			.OnTextCommitted_Lambda(Commit));
	}

	// Live rather than on commit: a filter is what a search box feeds, and it should narrow as the user types.
	if (Variant == TEXT("search"))
	{
		return SNew(SSearchBox)
			.InitialText(Value.Get())
			.HintText(Context.TextAttribute(TEXT("label")))
			.OnTextChanged_Lambda([Context](const FText& Text)
			{
				Context.SetProperty(TEXT("value"), MakeShared<FJsonValueString>(Text.ToString()));
			});
	}

	const TSharedRef<SEditableTextBox> TextBox = SNew(SEditableTextBox)
		.Text(Value)
		.IsReadOnly(Context.GetBool(TEXT("readOnly"), false))
		.HintText(Context.TextAttribute(Context.HasProperty(TEXT("hint")) ? TEXT("hint") : TEXT("label")))
		.OnTextCommitted_Lambda(Commit);
	if (Context.HasProperty(TEXT("font")) || Context.HasProperty(TEXT("fontSize")))
	{
		TextBox->SetFont(Context.GetFont(FAppStyle::Get().GetFontStyle("NormalFont")));
	}
	if (Context.GetBool(TEXT("autoFocus"), false))
	{
		const TWeakPtr<SEditableTextBox> WeakTextBox = TextBox;
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakTextBox](float)
		{
			if (const TSharedPtr<SEditableTextBox> Pinned = WeakTextBox.Pin())
			{
				FSlateApplication::Get().SetKeyboardFocus(Pinned, EFocusCause::SetDirectly);
			}
			return false;
		}));
	}
	return WithLabel(Context, TextBox);
}

// Read-only and borderless, so a highlighted snippet sits in a row like a Text while staying selectable.
static TSharedRef<SWidget> MakeCodeText(const FA2UIBuildContext& Context)
{
	return SNew(SMultiLineEditableText)
		.Text(Context.TextAttribute(TEXT("text")))
		.IsReadOnly(true)
		.AutoWrapText(Context.GetBool(TEXT("wrap"), false))
		.Marshaller(MakeSyntaxMarshaller(Context));
}

static TSharedRef<SWidget> MakeCheckBox(const FA2UIBuildContext& Context)
{
	const TAttribute<bool> Value = Context.BoolAttribute(TEXT("value"));
	return SNew(SCheckBox)
		.IsChecked_Lambda([Value]()
		{
			return Value.Get() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
		})
		.OnCheckStateChanged_Lambda([Context](ECheckBoxState State)
		{
			Context.SetProperty(TEXT("value"), MakeShared<FJsonValueBoolean>(State == ECheckBoxState::Checked));
			Context.FireAction(TEXT("action"));
		})
		[
			SNew(STextBlock).Text(Context.TextAttribute(TEXT("label")))
		];
}

static TSharedRef<SWidget> MakeSlider(const FA2UIBuildContext& Context)
{
	const float Min = static_cast<float>(Context.GetNumber(TEXT("min"), 0.0));
	const float Max = static_cast<float>(Context.GetNumber(TEXT("max"), 1.0));
	const float Step = static_cast<float>(Context.GetNumber(TEXT("step"), 0.0));
	const TAttribute<double> Value = Context.NumberAttribute(TEXT("value"), Min);

	// The value follows the drag; "action" fires once, when the drag lets go, as a text field's does on commit.
	return WithLabel(Context, SNew(SHorizontalBox)
		+ SHorizontalBox::Slot().FillWidth(1.0f).VAlign(VAlign_Center)
		[
			SNew(SSlider)
				.MinValue(Min)
				.MaxValue(Max)
				.StepSize(Step > 0.0f ? Step : 0.01f)
				.MouseUsesStep(Step > 0.0f)
				.Value_Lambda([Value]()
				{
					return static_cast<float>(Value.Get());
				})
				.OnValueChanged_Lambda([Context](float NewValue)
				{
					Context.SetProperty(TEXT("value"), MakeShared<FJsonValueNumber>(NewValue));
				})
				.OnMouseCaptureEnd_Lambda([Context]()
				{
					Context.FireAction(TEXT("action"));
				})
				.OnControllerCaptureEnd_Lambda([Context]()
				{
					Context.FireAction(TEXT("action"));
				})
		]
		+ SHorizontalBox::Slot().AutoWidth().Padding(6.0f, 0.0f, 0.0f, 0.0f).VAlign(VAlign_Center)
		[
			SNew(STextBlock)
				.Text_Lambda([Value]()
				{
					return FText::AsNumber(Value.Get());
				})
				.MinDesiredWidth(36.0f)
		]);
}

static TSharedRef<SWidget> MakeChoicePicker(const FA2UIBuildContext& Context)
{
	struct FOption
	{
		FString Label;
		FString Value;
	};
	const TSharedRef<TArray<FOption>> Options = MakeShared<TArray<FOption>>();
	const TSharedPtr<FJsonValue> OptionValues = Context.ResolveProperty(TEXT("options"));
	const TArray<TSharedPtr<FJsonValue>>* OptionArray = nullptr;
	if (OptionValues.IsValid() && OptionValues->TryGetArray(OptionArray))
	{
		for (const TSharedPtr<FJsonValue>& OptionValue : *OptionArray)
		{
			const TSharedPtr<FJsonObject>* Option = nullptr;
			if (OptionValue.IsValid() && OptionValue->TryGetObject(Option))
			{
				Options->Add(FOption{ (*Option)->GetStringField(TEXT("label")), (*Option)->GetStringField(TEXT("value")) });
			}
		}
	}

	const auto SelectedValue = [Context]() -> FString
	{
		const TSharedPtr<FJsonValue> Value = Context.ResolveProperty(TEXT("value"));
		const TArray<TSharedPtr<FJsonValue>>* Values = nullptr;
		if (Value.IsValid() && Value->TryGetArray(Values) && Values->Num() > 0 && (*Values)[0].IsValid())
		{
			return (*Values)[0]->AsString();
		}
		return Value.IsValid() ? Value->AsString() : FString();
	};
	const auto SelectedLabel = [Options, SelectedValue]() -> FText
	{
		const FString Value = SelectedValue();
		for (const FOption& Option : *Options)
		{
			if (Option.Value == Value)
			{
				return FText::FromString(Option.Label);
			}
		}
		return FText::FromString(Value);
	};

	// Written back in the shape the model holds: the basic catalog binds a list, a Verse level is a bare string.
	const TSharedPtr<FJsonValue> CurrentValue = Context.ResolveProperty(TEXT("value"));
	const bool bListValued = CurrentValue.IsValid() && CurrentValue->Type == EJson::Array;
	const auto WriteValue = [Context, bListValued](const FString& Value)
	{
		if (bListValued)
		{
			TArray<TSharedPtr<FJsonValue>> Selected;
			Selected.Add(MakeShared<FJsonValueString>(Value));
			Context.SetProperty(TEXT("value"), MakeShared<FJsonValueArray>(Selected));
		}
		else
		{
			Context.SetProperty(TEXT("value"), MakeShared<FJsonValueString>(Value));
		}
	};

	if (Context.GetString(TEXT("variant")) == TEXT("segmented"))
	{
		const TSharedRef<SSegmentedControl<FString>> Control = SNew(SSegmentedControl<FString>)
			.IsEnabled(Context.BoolAttribute(TEXT("enabled"), true))
			.Value_Lambda(SelectedValue)
			.OnValueChanged_Lambda([Context, WriteValue](FString NewValue)
			{
				WriteValue(NewValue);
				Context.FireAction(TEXT("action"));
			});
		for (const FOption& Option : *Options)
		{
			Control->AddSlot(Option.Value).Text(FText::FromString(Option.Label));
		}
		return WithLabel(Context, Control);
	}

	const TSharedRef<SComboButton> ComboButton = SNew(SComboButton)
		.IsEnabled(Context.BoolAttribute(TEXT("enabled"), true))
		.ButtonContent()
		[
			SNew(SBox).MinDesiredWidth(90.0f)
			[
				SNew(STextBlock).Text_Lambda(SelectedLabel).Font(Context.GetFont(FAppStyle::Get().GetFontStyle("NormalFont")))
			]
		];
	const TWeakPtr<SComboButton> WeakComboButton = ComboButton;
	ComboButton->SetOnGetMenuContent(FOnGetContent::CreateLambda([Context, Options, WeakComboButton, WriteValue]()
	{
		const TSharedRef<SVerticalBox> Menu = SNew(SVerticalBox);
		for (const FOption& Option : *Options)
		{
			const FString Value = Option.Value;
			Menu->AddSlot().AutoHeight()
			[
				SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.HAlign(HAlign_Left)
					.Text(FText::FromString(Option.Label))
					.OnClicked_Lambda([Context, Value, WeakComboButton, WriteValue]()
					{
						WriteValue(Value);
						if (const TSharedPtr<SComboButton> Pinned = WeakComboButton.Pin())
						{
							Pinned->SetIsOpen(false);
						}
						Context.FireAction(TEXT("action"));
						return FReply::Handled();
					})
			];
		}
		return StaticCastSharedRef<SWidget>(SNew(SBorder).BorderImage(FAppStyle::GetBrush("Menu.Background")).Padding(4.0f)[Menu]);
	}));

	return WithLabel(Context, ComboButton);
}

static FString EscapeScopeSegment(const FString& ScopePath)
{
	FString Escaped = ScopePath.Replace(TEXT("~"), TEXT("~0"));
	Escaped.ReplaceInline(TEXT("/"), TEXT("~1"));
	return Escaped;
}

struct FSearchPickerEntry
{
	TSharedPtr<FJsonObject> Item;
	FString Label;
	FString Detail;
	TOptional<FLinearColor> Color;
};

struct FSearchPickerState
{
	FString Filter;
	TArray<TSharedPtr<FSearchPickerEntry>> All;
	TArray<TSharedPtr<FSearchPickerEntry>> Shown;
	TSharedPtr<SListView<TSharedPtr<FSearchPickerEntry>>> List;

	void Refresh()
	{
		Shown.Reset();
		for (const TSharedPtr<FSearchPickerEntry>& Entry : All)
		{
			if (Filter.IsEmpty() || Entry->Label.Contains(Filter) || Entry->Detail.Contains(Filter))
			{
				Shown.Add(Entry);
			}
		}
		if (List.IsValid())
		{
			List->RequestListRefresh();
		}
	}
};

// The picker's own state lives under /ui/pickers/<id>@<scope>: its toggles, and while the menu is open the item
// being described or picked, so label, color, filter and set expressions resolve in that scope as item/... and toggles/...
static TSharedRef<SWidget> MakeSearchPicker(const FA2UIBuildContext& Context)
{
	const FString StatePath = FString::Printf(TEXT("/ui/pickers/%s@%s"), *Context.GetId(), *EscapeScopeSegment(Context.ScopePath));
	const FString Child = Context.GetString(TEXT("child"));
	const TSharedRef<SComboButton> ComboButton = SNew(SComboButton)
		.ButtonStyle(FAppStyle::Get(), "SimpleButton")
		.HasDownArrow(false)
		.ButtonContent()
		[
			Child.IsEmpty() ? MakeIcon(Context, TEXT("Icons.Plus")) : Context.BuildChild(Child)
		];
	if (Context.HasProperty(TEXT("tooltip")))
	{
		ComboButton->SetToolTipText(Context.TextAttribute(TEXT("tooltip")));
	}

	const TWeakPtr<SComboButton> WeakComboButton = ComboButton;
	ComboButton->SetOnGetMenuContent(FOnGetContent::CreateLambda([Context, StatePath, WeakComboButton]()
	{
		const TSharedRef<FSearchPickerState> State = MakeShared<FSearchPickerState>();
		const TArray<TSharedPtr<FJsonValue>>* ToggleSpecs = nullptr;
		Context.Component->TryGetArrayField(TEXT("toggles"), ToggleSpecs);
		if (ToggleSpecs != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& ToggleValue : *ToggleSpecs)
			{
				const TSharedPtr<FJsonObject>* Toggle = nullptr;
				FString ToggleId;
				if (ToggleValue.IsValid() && ToggleValue->TryGetObject(Toggle) && (*Toggle)->TryGetStringField(TEXT("id"), ToggleId)
					&& !Context.Model->Resolve(StatePath / TEXT("toggles") / ToggleId).IsValid())
				{
					const TSharedPtr<FJsonValue> Default = Context.Model->ResolveProperty((*Toggle)->TryGetField(TEXT("default")), Context.ScopePath);
					Context.Surface.SetModelValue(StatePath / TEXT("toggles") / ToggleId, MakeShared<FJsonValueBoolean>(ValueToBool(Default, false)));
				}
			}
		}

		TSharedPtr<FJsonValue> ItemsValue = Context.ResolveProperty(TEXT("items"));
		FString ItemsText;
		if (ItemsValue.IsValid() && ItemsValue->TryGetString(ItemsText))
		{
			ItemsValue.Reset();
			FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(ItemsText), ItemsValue);
		}
		TArray<TSharedPtr<FJsonObject>> Items;
		const TArray<TSharedPtr<FJsonValue>>* ItemValues = nullptr;
		if (ItemsValue.IsValid() && ItemsValue->TryGetArray(ItemValues))
		{
			for (const TSharedPtr<FJsonValue>& ItemValue : *ItemValues)
			{
				const TSharedPtr<FJsonObject>* Item = nullptr;
				if (ItemValue.IsValid() && ItemValue->TryGetObject(Item))
				{
					Items.Add(*Item);
				}
			}
		}

		const auto Describe = [Context, StatePath, State, Items]()
		{
			State->All.Reset();
			const TSharedPtr<FJsonValue> LabelProperty = Context.Component->TryGetField(TEXT("label"));
			const TSharedPtr<FJsonValue> DetailProperty = Context.Component->TryGetField(TEXT("detail"));
			const TSharedPtr<FJsonValue> ColorProperty = Context.Component->TryGetField(TEXT("color"));
			const TSharedPtr<FJsonValue> FilterProperty = Context.Component->TryGetField(TEXT("filter"));
			for (const TSharedPtr<FJsonObject>& Item : Items)
			{
				Context.Model->Set(StatePath / TEXT("item"), MakeShared<FJsonValueObject>(Item));
				if (FilterProperty.IsValid() && !ValueToBool(Context.Model->ResolveProperty(FilterProperty, StatePath), true))
				{
					continue;
				}

				const TSharedRef<FSearchPickerEntry> Entry = MakeShared<FSearchPickerEntry>();
				Entry->Item = Item;
				Entry->Label = LabelProperty.IsValid() ? ValueToString(Context.Model->ResolveProperty(LabelProperty, StatePath), FString()) : Item->GetStringField(TEXT("label"));
				Entry->Detail = DetailProperty.IsValid() ? ValueToString(Context.Model->ResolveProperty(DetailProperty, StatePath), FString()) : FString();
				if (ColorProperty.IsValid())
				{
					const FString ColorText = ValueToString(Context.Model->ResolveProperty(ColorProperty, StatePath), FString());
					if (!ColorText.IsEmpty())
					{
						Entry->Color = ParseColor(ColorText, FLinearColor::White).GetSpecifiedColor();
					}
				}
				State->All.Add(Entry);
			}
			State->Refresh();
		};
		Describe();

		const auto Pick = [Context, StatePath, WeakComboButton](const TSharedPtr<FSearchPickerEntry>& Entry)
		{
			if (const TSharedPtr<SComboButton> Pinned = WeakComboButton.Pin())
			{
				Pinned->SetIsOpen(false);
			}
			Context.Model->Set(StatePath / TEXT("item"), MakeShared<FJsonValueObject>(Entry->Item.ToSharedRef()));
			const TSharedPtr<FJsonValue> SetValue = Context.Component->TryGetField(TEXT("set"));
			TArray<TSharedPtr<FJsonValue>> Sets;
			const TArray<TSharedPtr<FJsonValue>>* SetList = nullptr;
			if (SetValue.IsValid() && SetValue->TryGetArray(SetList))
			{
				Sets = *SetList;
			}
			else if (SetValue.IsValid())
			{
				Sets.Add(SetValue);
			}
			for (const TSharedPtr<FJsonValue>& SetEntry : Sets)
			{
				const TSharedPtr<FJsonObject>* Set = nullptr;
				FString Path;
				if (SetEntry.IsValid() && SetEntry->TryGetObject(Set) && (*Set)->TryGetStringField(TEXT("path"), Path))
				{
					Context.Surface.SetModelValue(FA2UIDataModel::JoinPath(Context.ScopePath, Path), Context.Model->ResolveProperty((*Set)->TryGetField(TEXT("value")), StatePath));
				}
			}
			Context.FireAction(TEXT("action"));
		};

		State->List = SNew(SListView<TSharedPtr<FSearchPickerEntry>>)
			.ListItemsSource(&State->Shown)
			.SelectionMode(ESelectionMode::Single)
			.OnGenerateRow_Lambda([](TSharedPtr<FSearchPickerEntry> Entry, const TSharedRef<STableViewBase>& Owner)
			{
				const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox);
				if (Entry->Color.IsSet())
				{
					Row->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 6.0f, 0.0f)
					[
						SNew(SColorBlock).Size(FVector2D(10.0f, 4.0f)).Color(Entry->Color.GetValue())
					];
				}
				Row->AddSlot().FillWidth(1.0f).VAlign(VAlign_Center)
				[
					SNew(STextBlock).Text(FText::FromString(Entry->Label))
				];
				if (!Entry->Detail.IsEmpty())
				{
					Row->AddSlot().AutoWidth().VAlign(VAlign_Center)
					[
						SNew(STextBlock)
							.Text(FText::FromString(Entry->Detail))
							.Font(FCoreStyle::GetDefaultFontStyle("Regular", 7))
							.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					];
				}
				return SNew(STableRow<TSharedPtr<FSearchPickerEntry>>, Owner).Padding(FMargin(6.0f, 2.0f))[Row];
			})
			.OnSelectionChanged_Lambda([Pick](TSharedPtr<FSearchPickerEntry> Entry, ESelectInfo::Type SelectInfo)
			{
				if (Entry.IsValid() && SelectInfo != ESelectInfo::Direct)
				{
					Pick(Entry);
				}
			});

		const TSharedRef<SHorizontalBox> Footer = SNew(SHorizontalBox);
		if (ToggleSpecs != nullptr)
		{
			for (const TSharedPtr<FJsonValue>& ToggleValue : *ToggleSpecs)
			{
				const TSharedPtr<FJsonObject>* Toggle = nullptr;
				FString ToggleId;
				if (!ToggleValue.IsValid() || !ToggleValue->TryGetObject(Toggle) || !(*Toggle)->TryGetStringField(TEXT("id"), ToggleId))
				{
					continue;
				}

				const FString TogglePath = StatePath / TEXT("toggles") / ToggleId;
				FString ToggleLabel;
				(*Toggle)->TryGetStringField(TEXT("label"), ToggleLabel);
				Footer->AddSlot().AutoWidth().VAlign(VAlign_Center).Padding(0.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(SCheckBox)
						.IsChecked_Lambda([Context, TogglePath]()
						{
							return ValueToBool(Context.Model->Resolve(TogglePath), false) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
						})
						.OnCheckStateChanged_Lambda([Context, TogglePath, Describe](ECheckBoxState NewState)
						{
							Context.Surface.SetModelValue(TogglePath, MakeShared<FJsonValueBoolean>(NewState == ECheckBoxState::Checked));
							Describe();
						})
						[
							SNew(STextBlock).Text(FText::FromString(ToggleLabel))
						]
				];
			}
		}
		Footer->AddSlot().FillWidth(1.0f).HAlign(HAlign_Right).VAlign(VAlign_Center)
		[
			SNew(STextBlock)
				.Text_Lambda([State]()
				{
					return FText::Format(LOCTEXT("SearchPickerCount", "{0} items"), State->Shown.Num());
				})
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		];

		return StaticCastSharedRef<SWidget>(SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("Menu.Background"))
			.Padding(4.0f)
			[
				SNew(SBox)
					.WidthOverride(static_cast<float>(Context.GetNumber(TEXT("width"), 320.0)))
					.MaxDesiredHeight(static_cast<float>(Context.GetNumber(TEXT("maxHeight"), 400.0)))
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(2.0f)
					[
						SNew(SSearchBox)
							.OnTextChanged_Lambda([State](const FText& Text)
							{
								State->Filter = Text.ToString();
								State->Refresh();
							})
					]
					+ SVerticalBox::Slot().FillHeight(1.0f).Padding(2.0f)
					[
						State->List.ToSharedRef()
					]
					+ SVerticalBox::Slot().AutoHeight().Padding(2.0f)
					[
						Footer
					]
				]
			]);
	}));
	return ComboButton;
}

// The picker is a window of its own that may outlive the surface, so every callback checks the surface first.
static TSharedRef<SWidget> MakeColorPicker(const FA2UIBuildContext& Context)
{
	const TAttribute<double> Red = Context.NumberAttribute(TEXT("red"), 0.0);
	const TAttribute<double> Green = Context.NumberAttribute(TEXT("green"), 0.0);
	const TAttribute<double> Blue = Context.NumberAttribute(TEXT("blue"), 0.0);
	const TWeakPtr<SA2UISurface> WeakSurface = StaticCastSharedRef<SA2UISurface>(Context.Surface.AsShared());
	const auto CurrentColor = [Red, Green, Blue]()
	{
		return FLinearColor(static_cast<float>(Red.Get()), static_cast<float>(Green.Get()), static_cast<float>(Blue.Get()));
	};
	const auto Write = [Context, WeakSurface](const FLinearColor& Color)
	{
		if (!WeakSurface.IsValid())
		{
			return;
		}

		Context.SetProperty(TEXT("red"), MakeShared<FJsonValueNumber>(Color.R));
		Context.SetProperty(TEXT("green"), MakeShared<FJsonValueNumber>(Color.G));
		Context.SetProperty(TEXT("blue"), MakeShared<FJsonValueNumber>(Color.B));
	};

	const TSharedRef<SWidget> Block = SNew(SColorBlock)
		.Size(FVector2D(48.0f, 18.0f))
		.CornerRadius(FVector4(3.0f, 3.0f, 3.0f, 3.0f))
		.Color_Lambda(CurrentColor)
		.OnMouseButtonDown_Lambda([Context, WeakSurface, CurrentColor, Write](const FGeometry&, const FPointerEvent& MouseEvent)
		{
			if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
			{
				return FReply::Unhandled();
			}

			const FLinearColor Original = CurrentColor();
			const TSharedRef<bool> bChanged = MakeShared<bool>(false);
			FColorPickerArgs PickerArgs;
			PickerArgs.InitialColor = Original;
			PickerArgs.bUseAlpha = false;
			PickerArgs.OnColorCommitted = FOnLinearColorValueChanged::CreateLambda([Write, bChanged](FLinearColor NewColor)
			{
				*bChanged = true;
				Write(NewColor);
			});
			PickerArgs.OnColorPickerCancelled = FOnColorPickerCancelled::CreateLambda([Write, bChanged, Original](FLinearColor)
			{
				*bChanged = false;
				Write(Original);
			});
			PickerArgs.OnColorPickerWindowClosed = FOnWindowClosed::CreateLambda([Context, WeakSurface, bChanged](const TSharedRef<SWindow>&)
			{
				const TSharedPtr<SA2UISurface> Surface = WeakSurface.Pin();
				if (!Surface.IsValid())
				{
					return;
				}

				Surface->EndExternalEdit();
				if (*bChanged)
				{
					Context.FireAction(TEXT("action"));
				}
			});
			if (OpenColorPicker(PickerArgs))
			{
				if (const TSharedPtr<SA2UISurface> Surface = WeakSurface.Pin())
				{
					Surface->BeginExternalEdit();
				}
			}
			return FReply::Handled();
		});
	return WithLabel(Context, Block);
}

static TSharedRef<SWidget> MakeTabs(const FA2UIBuildContext& Context)
{
	const TSharedPtr<FJsonValue> TabsValue = Context.Component->TryGetField(TEXT("tabs"));
	const TArray<TSharedPtr<FJsonValue>>* Tabs = nullptr;
	if (!TabsValue.IsValid() || !TabsValue->TryGetArray(Tabs) || Tabs->IsEmpty())
	{
		return SNullWidget::NullWidget;
	}

	const TSharedRef<SWidgetSwitcher> Switcher = SNew(SWidgetSwitcher);
	const TSharedRef<SSegmentedControl<int32>> Control = SNew(SSegmentedControl<int32>)
		.OnValueChanged_Lambda([Switcher](int32 Index)
		{
			Switcher->SetActiveWidgetIndex(Index);
		});
	int32 Index = 0;
	for (const TSharedPtr<FJsonValue>& TabValue : *Tabs)
	{
		const TSharedPtr<FJsonObject>* Tab = nullptr;
		if (!TabValue.IsValid() || !TabValue->TryGetObject(Tab))
		{
			continue;
		}

		Control->AddSlot(Index).Text(FText::FromString((*Tab)->GetStringField(TEXT("title"))));
		Switcher->AddSlot()[Context.BuildChild((*Tab)->GetStringField(TEXT("child")))];
		++Index;
	}
	Control->SetValue(0);

	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(ChildPadding)
		[
			Control
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(ChildPadding)
		[
			Switcher
		];
}

static TSharedRef<SWidget> MakeModal(const FA2UIBuildContext& Context)
{
	const FString Trigger = Context.GetString(TEXT("trigger"));
	const FString ContentId = Context.GetString(TEXT("content"));
	return SNew(SComboButton)
		.HasDownArrow(false)
		.ButtonStyle(FAppStyle::Get(), "SimpleButton")
		.ButtonContent()
		[
			Trigger.IsEmpty() ? SNullWidget::NullWidget : Context.BuildChild(Trigger)
		]
		.MenuContent()
		[
			SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("Menu.Background"))
				.Padding(8.0f)
				[
					ContentId.IsEmpty() ? SNullWidget::NullWidget : Context.BuildChild(ContentId)
				]
		];
}

void FA2UICatalog::RegisterBasicComponents(FA2UICatalog& Catalog)
{
	Catalog.Register(TEXT("Row"), &MakeRow);
	Catalog.Register(TEXT("Column"), &MakeColumn);
	Catalog.Register(TEXT("Text"), &MakeText);
	Catalog.Register(TEXT("List"), &MakeList);
	Catalog.Register(TEXT("Card"), &MakeCard);
	Catalog.Register(TEXT("Divider"), &MakeDivider);
	Catalog.Register(TEXT("Box"), &MakeBox);
	Catalog.Register(TEXT("Collapsible"), &MakeCollapsible);
	Catalog.Register(TEXT("Switch"), &MakeSwitch);
	Catalog.Register(TEXT("Button"), &MakeButton);
	Catalog.Register(TEXT("Image"), &MakeImage);
	Catalog.Register(TEXT("Menu"), &MakeMenu);
	Catalog.Register(TEXT("Shortcut"), &MakeShortcut);
	Catalog.Register(TEXT("CodeText"), &MakeCodeText);
	Catalog.Register(TEXT("TextField"), &MakeTextField);
	Catalog.Register(TEXT("CheckBox"), &MakeCheckBox);
	Catalog.Register(TEXT("Slider"), &MakeSlider);
	Catalog.Register(TEXT("ChoicePicker"), &MakeChoicePicker);
	Catalog.Register(TEXT("SearchPicker"), &MakeSearchPicker);
	Catalog.Register(TEXT("ColorPicker"), &MakeColorPicker);
	Catalog.Register(TEXT("Tabs"), &MakeTabs);
	Catalog.Register(TEXT("Modal"), &MakeModal);
	RegisterDataComponents(Catalog);
	RegisterBarComponents(Catalog);
}

} // namespace UE::A2UI

#undef LOCTEXT_NAMESPACE
