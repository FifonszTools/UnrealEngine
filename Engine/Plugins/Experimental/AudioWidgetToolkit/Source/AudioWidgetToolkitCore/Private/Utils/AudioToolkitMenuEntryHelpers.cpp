// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Utils/AudioToolkitMenuEntryHelpers.h"

#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/Commands/UserInterfaceActionType.h"
#include "Framework/MultiBox/MultiBox.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/IConsoleManager.h"
#include "Input/Events.h"
#include "Input/Reply.h"
#include "InputCoreTypes.h"
#include "Layout/Children.h"
#include "Layout/Geometry.h"
#include "Layout/WidgetPath.h"
#include "Math/NumericLimits.h"
#include "Math/Vector2D.h"
#include "Misc/AssertionMacros.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateTypes.h"
#include "Textures/SlateIcon.h"
#include "Utils/AudioToolkitCoreStyle.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Colors/SColorPicker.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/NumericTypeInterface.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AudioToolkitMenuEntryHelpers"

namespace UE::Audio::WidgetToolkit::MenuEntryHelpers
{
	namespace AudioToolkitMenuEntryHelpersPrivate
	{
		bool bAlignContextMenuRows = true;
		FAutoConsoleVariableRef CVarAlignContextMenuRows(
			TEXT("au.WidgetToolkit.AlignContextMenuRows"),
			bAlignContextMenuRows,
			TEXT("1: context menu rows line their labels and controls up in columns. 0: the menu's default layout, with the menu's own labels and check boxes."),
			ECVF_Default);

		constexpr float ColorSwatchSize = 16.0f;
		constexpr float SpinBoxMinWidth = 80.0f;
		constexpr float ResetButtonPadding = 4.0f;

		// Less room above and below each option's text than the segmented buttons' style gives, to keep the row compact.
		const FMargin OptionButtonPadding(8.0f, 1.0f);

		// Room for the check box, with the spacing the menu's own entries use around it.
		constexpr float GutterWidth = 16.0f;
		const FMargin GutterPadding(2.0f, 0.0f, 8.0f, 0.0f);

		// The gap the menu's own labelled widget rows leave between the label and the widget.
		const FMargin LabelPadding(2.0f, 0.0f, 10.0f, 0.0f);

		// In its default layout the menu insets labelled widget rows this much further on the right than its own entries;
		// entries pad their reset button by it so every reset button lines up.
		constexpr float DefaultLayoutWidgetRowRightInset = 8.0f;

		// The menu's own entries pad their buttons with the block padding; widget rows get it too, plus the button's own side padding, so all rows line up.
		const FName MenuButtonStyleName = TEXT("Menu.Button");
		const FName MenuBlockPaddingName = TEXT("Menu.Block.Padding");
		const FName MenuLabelStyleName = TEXT("Menu.Label");

		// What fills a row's columns: an optional gutter glyph, the label, an optional control and the reset button.
		struct FRowContent
		{
			TAttribute<FText> Label;

			// The spin box rows of a section share a label column, so their spin boxes line up; other rows keep their label at its own width.
			bool bSharesLabelColumn = false;

			TSharedPtr<SWidget> GutterWidget;
			TSharedPtr<SWidget> ValueWidget;
			EHorizontalAlignment ValueAlignment = HAlign_Fill;
			TAttribute<bool> CanReset = false;
			FSimpleDelegate OnReset;
		};

		// The label column the spin box rows of one menu section share. It grows with each row the section gets, while the
		// menu is built, so it is read when the rows lay out, not when they are made.
		struct FSectionLabelColumn
		{
			float Width = 0.0f;
		};

		// The section the last row went into, so the next row in that section joins its label column.
		struct FLastRowSection
		{
			TWeakPtr<FMultiBox> MultiBox;
			int32 FirstBlockIndex = INDEX_NONE;
			TWeakPtr<FSectionLabelColumn> LabelColumn;
		};

		// Menus are built on the game thread only.
		FLastRowSection LastRowSection;

		// Shown only while InCanReset holds; hidden rather than collapsed, so the row keeps its width.
		TSharedRef<SWidget> MakeResetButton(const TAttribute<bool>& InCanReset, const FSimpleDelegate& InOnReset)
		{
			const FButtonStyle* ButtonStyle = CoreStyle::GetButtonStyle(CoreStyle::ResetToDefaultButtonStyleName);

			return SNew(SButton)
				.ButtonStyle(ButtonStyle ? ButtonStyle : &FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("NoBorder"))
				.Cursor(EMouseCursor::Hand)
				.ToolTipText(LOCTEXT("ResetToDefaultToolTip", "Reset to default"))
				.Visibility_Lambda([InCanReset]()
				{
					return InCanReset.Get() ? EVisibility::Visible : EVisibility::Hidden;
				})
				.OnClicked_Lambda([InOnReset]()
				{
					InOnReset.ExecuteIfBound();

					return FReply::Handled();
				})
				[
					SNew(SImage)
					.Image(CoreStyle::GetBrush(CoreStyle::ResetToDefaultBrushName))
					.ColorAndOpacity(FSlateColor::UseForeground())
				];
		}

		float MeasureMenuLabel(const FText& InLabel)
		{
			const FSlateFontInfo& LabelFont = FCoreStyle::Get().GetWidgetStyle<FTextBlockStyle>(MenuLabelStyleName).Font;

			return FSlateApplication::Get().GetRenderer()->GetFontMeasureService()->Measure(InLabel, LabelFont).X;
		}

		// Widens the label column of the section the menu's last block is in to fit InLabel, and returns that column.
		// Called once the row is in the menu: the menu adds a section's heading together with the section's first entry.
		TSharedRef<FSectionLabelColumn> JoinSectionLabelColumn(const FText& InLabel, const float InMinWidth, FMenuBuilder& InMenuBuilder)
		{
			const TSharedRef<FMultiBox> MultiBox = InMenuBuilder.GetMultiBox();

			// A section starts after a heading or a separator.
			const int32 FirstBlockIndex = 1 + MultiBox->GetBlocks().FindLastByPredicate([](const TSharedRef<const FMultiBlock>& InBlock)
			{
				return InBlock->IsPartOfHeading() || InBlock->IsSeparator();
			});

			TSharedPtr<FSectionLabelColumn> LabelColumn = LastRowSection.LabelColumn.Pin();

			if (!LabelColumn.IsValid() || !LastRowSection.MultiBox.HasSameObject(&MultiBox.Get()) || LastRowSection.FirstBlockIndex != FirstBlockIndex)
			{
				LabelColumn = MakeShared<FSectionLabelColumn>();
				LastRowSection = FLastRowSection{
					.MultiBox        = MultiBox,
					.FirstBlockIndex = FirstBlockIndex,
					.LabelColumn     = LabelColumn };
			}

			LabelColumn->Width = FMath::Max3(LabelColumn->Width, InMinWidth, MeasureMenuLabel(InLabel));

			return LabelColumn.ToSharedRef();
		}

		// Adds the label, control and reset button columns that follow the gutter.
		void AddColumnsAfterGutter(SHorizontalBox& OutRow, const FRowContent& InContent, const TSharedRef<FSectionLabelColumn>& InLabelColumn, const FAudioToolkitContextMenuLayoutSettings& InLayout, const FMargin& InLabelPadding)
		{
			// Label
			OutRow.AddSlot()
				.AutoWidth()
				.Padding(InLabelPadding)
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.MinDesiredWidth_Lambda([InLabelColumn]()
					{
						return FOptionalSize(InLabelColumn->Width);
					})
					[
						SNew(STextBlock)
						.TextStyle(FCoreStyle::Get(), MenuLabelStyleName)
						.Text(InContent.Label)
					]
				];

			// Fills the rest of the row, so every row's reset button sits on the menu's right edge.
			OutRow.AddSlot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.MinDesiredWidth(InLayout.ValueWidth)
					.HAlign(InContent.ValueAlignment)
					[
						InContent.ValueWidget.IsValid() ? InContent.ValueWidget.ToSharedRef() : SNullWidget::NullWidget
					]
				];

			// Reset button
			OutRow.AddSlot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(ResetButtonPadding, 0.0f, 0.0f, 0.0f)
				[
					MakeResetButton(InContent.CanReset, InContent.OnReset)
				];
		}

		TSharedRef<SWidget> MakeRowColumns(const FRowContent& InContent, const TSharedRef<FSectionLabelColumn>& InLabelColumn, const FAudioToolkitContextMenuLayoutSettings& InLayout)
		{
			const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox)

				// Gutter
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(GutterPadding)
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.WidthOverride(GutterWidth)
					.HAlign(HAlign_Center)
					.VAlign(VAlign_Center)
					[
						InContent.GutterWidget.IsValid() ? InContent.GutterWidget.ToSharedRef() : SNullWidget::NullWidget
					]
				];

			AddColumnsAfterGutter(*Row, InContent, InLabelColumn, InLayout, LabelPadding);

			return Row;
		}

		// Adds InRow to the menu, then fills it with InContent's columns.
		template <typename RowWidgetType>
		void AddRowWidget(const TSharedRef<RowWidgetType>& InRow, const FRowContent& InContent, const FAudioToolkitContextMenuLayoutSettings& InLayout, FMenuBuilder& OutMenuBuilder)
		{
			// No label, so the menu adds no indent of its own and the row's padding places every column. The menu's search
			// matches a label-less row by its first text block, which is the row's label.
			constexpr bool bNoIndent = true;
			constexpr bool bSearchable = true;

			OutMenuBuilder.AddWidget(InRow, FText::GetEmpty(), bNoIndent, bSearchable);

			const TSharedRef<FSectionLabelColumn> LabelColumn = InContent.bSharesLabelColumn
				? JoinSectionLabelColumn(InContent.Label.Get(), InLayout.LabelWidth, OutMenuBuilder)
				: MakeShared<FSectionLabelColumn>(FSectionLabelColumn{ .Width = InLayout.LabelWidth });

			InRow->SetContent(MakeRowColumns(InContent, LabelColumn, InLayout));
		}

		// The control and its reset button, for a row whose label the menu draws.
		TSharedRef<SWidget> MakeControlWithResetButton(const FRowContent& InContent, const FAudioToolkitContextMenuLayoutSettings& InLayout)
		{
			// The menu stretches this to its right edge; the control fills it, so the reset button sits on that edge.
			return SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.MinDesiredWidth(InLayout.ValueWidth)
					.HAlign(InContent.ValueAlignment)
					[
						InContent.ValueWidget.IsValid() ? InContent.ValueWidget.ToSharedRef() : SNullWidget::NullWidget
					]
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(ResetButtonPadding, 0.0f, 0.0f, 0.0f)
				[
					MakeResetButton(InContent.CanReset, InContent.OnReset)
				];
		}

		// A row holding a control: not clickable itself, padded to line up with the clickable rows.
		void AddValueRow(const FRowContent& InContent, const FText& InToolTip, const FAudioToolkitContextMenuLayoutSettings& InLayout, FMenuBuilder& OutMenuBuilder)
		{
			if (!bAlignContextMenuRows)
			{
				// The menu's default layout: it draws the label, taken once when the menu opens.
				constexpr bool bNoIndent = false;
				constexpr bool bSearchable = true;

				OutMenuBuilder.AddWidget(MakeControlWithResetButton(InContent, InLayout), InContent.Label.Get(), bNoIndent, bSearchable, InToolTip);

				return;
			}

			const FMargin& ButtonPadding = FCoreStyle::Get().GetWidgetStyle<FButtonStyle>(MenuButtonStyleName).NormalPadding;
			const FMargin RowPadding = FCoreStyle::Get().GetMargin(MenuBlockPaddingName) + FMargin(ButtonPadding.Left, 0.0f, ButtonPadding.Right, 0.0f);

			AddRowWidget(
				SNew(SBox)
				.Padding(RowPadding)
				.ToolTipText(InToolTip),
				InContent,
				InLayout,
				OutMenuBuilder);
		}

		// A row that highlights on hover like the menu's own entries and runs InOnClicked when clicked anywhere but its reset button.
		// Like the menu's own entries, a click closes a menu built to close after a selection.
		void AddClickableRow(const FRowContent& InContent, const FText& InToolTip, const FSimpleDelegate& InOnClicked, const FAudioToolkitContextMenuLayoutSettings& InLayout, FMenuBuilder& OutMenuBuilder)
		{
			const bool bCloseMenuOnClick = OutMenuBuilder.GetMultiBox()->ShouldCloseWindowAfterMenuSelection();

			AddRowWidget(
				SNew(SButton)
				.ButtonStyle(FCoreStyle::Get(), MenuButtonStyleName)
				.ContentPadding(FCoreStyle::Get().GetMargin(MenuBlockPaddingName))
				.ToolTipText(InToolTip)
				.OnClicked_Lambda([InOnClicked, bCloseMenuOnClick]()
				{
					// Closed before the click runs, as the menu's own entries do, so a menu the click opens stays open.
					if (bCloseMenuOnClick)
					{
						FSlateApplication::Get().DismissAllMenus();
					}

					InOnClicked.ExecuteIfBound();

					return FReply::Handled();
				}),
				InContent,
				InLayout,
				OutMenuBuilder);
		}

		// A value passed unbound would never change, so the row keeps it instead and updates it on each change.
		template <typename ValueType, typename DelegateType>
		void HoldUnboundValue(TAttribute<ValueType>& InOutValue, DelegateType& InOutOnChanged)
		{
			if (InOutValue.IsBound())
			{
				return;
			}

			const TSharedRef<ValueType> HeldValue = MakeShared<ValueType>(InOutValue.Get());

			InOutValue = TAttribute<ValueType>::CreateLambda([HeldValue]()
			{
				return *HeldValue;
			});

			InOutOnChanged = DelegateType::CreateLambda([HeldValue, OnChanged = InOutOnChanged](const ValueType InNewValue)
			{
				*HeldValue = InNewValue;
				OnChanged.ExecuteIfBound(InNewValue);
			});
		}

		// Spin boxes take optional bounds and digits; the params give plain ones.
		template <typename ValueType>
		TAttribute<TOptional<ValueType>> ToOptionalAttribute(const TAttribute<ValueType>& InAttribute)
		{
			if (!InAttribute.IsBound())
			{
				return TOptional<ValueType>(InAttribute.Get());
			}

			return TAttribute<TOptional<ValueType>>::CreateLambda([InAttribute]()
			{
				return TOptional<ValueType>(InAttribute.Get());
			});
		}

		// The menu's check box, showing InIsChecked. Clicks go to the row, not the glyph.
		TSharedRef<SWidget> MakeGutterCheckBox(const TAttribute<bool>& InIsChecked)
		{
			return SNew(SCheckBox)
				.Style(FCoreStyle::Get(), "Menu.CheckBox")
				.Visibility(EVisibility::HitTestInvisible)
				.IsChecked_Lambda([InIsChecked]()
				{
					return InIsChecked.Get() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				});
		}

		// The reset button of a choice row: shown while the selection differs from the reset index, which it selects.
		void SetChoiceReset(FRowContent& OutContent, const TAttribute<int32>& InSelectedIndex, const TDelegate<void(int32)>& InOnSelected, const TAttribute<TOptional<int32>>& InResetIndex)
		{
			OutContent.CanReset = TAttribute<bool>::CreateLambda([InSelectedIndex, InResetIndex]()
			{
				const TOptional<int32> Reset = InResetIndex.Get();

				return Reset.IsSet() && InSelectedIndex.Get() != Reset.GetValue();
			});

			OutContent.OnReset = FSimpleDelegate::CreateLambda([InOnSelected, InResetIndex]()
			{
				const TOptional<int32> Reset = InResetIndex.Get();

				if (Reset.IsSet())
				{
					InOnSelected.ExecuteIfBound(Reset.GetValue());
				}
			});
		}
	}

	void AddColorMenuEntry(
		const FText& InLabel,
		const TAttribute<FLinearColor>& InColor,
		const FOnLinearColorValueChanged& InOnColorCommitted,
		const TSharedRef<SWidget>& InParentWidget,
		FMenuBuilder& OutMenuBuilder,
		const FAudioToolkitContextMenuLayoutSettings& InLayout,
		const TAttribute<TOptional<FLinearColor>>& InResetColor)
	{
		const FAudioToolkitColorMenuEntryParams Params{
			.Label            = InLabel,
			.Color            = InColor,
			.OnColorCommitted = InOnColorCommitted,
			.ResetColor       = InResetColor };

		AddColorMenuEntry(Params, InParentWidget, OutMenuBuilder, InLayout);
	}

	void AddColorMenuEntry(const FAudioToolkitColorMenuEntryParams& InParams, const TSharedRef<SWidget>& InParentWidget, FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout)
	{
		using namespace AudioToolkitMenuEntryHelpersPrivate;

		TAttribute<FLinearColor> Color = InParams.Color;
		FOnLinearColorValueChanged OnColorCommitted = InParams.OnColorCommitted;
		HoldUnboundValue(Color, OnColorCommitted);

		const FSimpleDelegate OnColorEditFinished = InParams.OnColorEditFinished;
		const TAttribute<TOptional<FLinearColor>> ResetColor = InParams.ResetColor;
		const bool bOnlyRefreshOnMouseUp = InParams.bOnlyRefreshOnMouseUp;

		FRowContent Content;
		Content.Label = InParams.Label;
		Content.ValueAlignment = HAlign_Left;

		Content.ValueWidget = SNew(SColorBlock)
			.Color(Color)
			.Size(FVector2D(ColorSwatchSize, ColorSwatchSize))
			.OnMouseButtonDown_Lambda([Color, OnColorCommitted, OnColorEditFinished, bOnlyRefreshOnMouseUp, InParentWidget](const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
			{
				if (InMouseEvent.GetEffectingButton() != EKeys::LeftMouseButton)
				{
					return FReply::Unhandled();
				}

				FColorPickerArgs PickerArgs(Color.Get(), OnColorCommitted);
				PickerArgs.bUseAlpha = true;
				PickerArgs.bOnlyRefreshOnMouseUp = bOnlyRefreshOnMouseUp;
				PickerArgs.OnColorPickerWindowClosed = FOnWindowClosed::CreateLambda([OnColorEditFinished](const TSharedRef<SWindow>& InWindow)
				{
					OnColorEditFinished.ExecuteIfBound();
				});
				PickerArgs.ParentWidget = InParentWidget;

				OpenColorPicker(PickerArgs);

				return FReply::Handled();
			});

		Content.CanReset = TAttribute<bool>::CreateLambda([Color, ResetColor]()
		{
			const TOptional<FLinearColor> Reset = ResetColor.Get();

			return Reset.IsSet() && Color.Get() != Reset.GetValue();
		});

		Content.OnReset = FSimpleDelegate::CreateLambda([OnColorCommitted, OnColorEditFinished, ResetColor]()
		{
			const TOptional<FLinearColor> Reset = ResetColor.Get();

			if (Reset.IsSet())
			{
				OnColorCommitted.ExecuteIfBound(Reset.GetValue());
				OnColorEditFinished.ExecuteIfBound();
			}
		});

		AddValueRow(Content, InParams.ToolTip, InLayout, OutMenuBuilder);
	}

	void AddSpinBoxMenuEntry(const FAudioToolkitSpinBoxMenuEntryParams& InParams, FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout)
	{
		using namespace AudioToolkitMenuEntryHelpersPrivate;

		ensureMsgf(!InParams.OnReset.IsBound() || InParams.Value.IsBound(), TEXT("Spin box menu entry '%s' has an OnReset but an unbound Value, which its reset cannot update."), *InParams.Label.Get().ToString());

		TAttribute<float> Value = InParams.Value;
		SSpinBox<float>::FOnValueChanged OnValueChanged = InParams.OnValueChanged;
		HoldUnboundValue(Value, OnValueChanged);

		const FSimpleDelegate OnEditFinished = InParams.OnEditFinished;
		SSpinBox<float>::FOnValueCommitted OnValueCommitted;

		if (OnEditFinished.IsBound())
		{
			OnValueCommitted = SSpinBox<float>::FOnValueCommitted::CreateLambda([OnValueChanged, OnEditFinished](float InValue, ETextCommit::Type InCommitType)
			{
				OnValueChanged.ExecuteIfBound(InValue);
				OnEditFinished.ExecuteIfBound();
			});
		}

		const TAttribute<float> Delta = InParams.Delta;
		const TOptional<int32> MaxFractionalDigits = InParams.FractionalDigits;
		const TOptional<int32> MinFractionalDigits = InParams.MinFractionalDigits.Get(InParams.FractionalDigits);
		const TAttribute<TOptional<float>> ResetValue = InParams.ResetValue;
		const FSimpleDelegate OnReset = InParams.OnReset;

		FRowContent Content;
		Content.Label = InParams.Label;
		Content.bSharesLabelColumn = true;

		// The spin box copies its slider range from MinValue and MaxValue once, when built, so the range is passed as well
		// for bounds that change while the menu is open.
		const TAttribute<TOptional<float>> MinValue = ToOptionalAttribute(InParams.MinValue);
		const TAttribute<TOptional<float>> MaxValue = ToOptionalAttribute(InParams.MaxValue);

		// The compact menu style is part of the aligned layout; the default layout keeps the spin box's own style.
		const FSpinBoxStyle* SpinBoxStyle = bAlignContextMenuRows ? CoreStyle::GetSpinBoxStyle(CoreStyle::MenuSpinBoxStyleName) : nullptr;

		// The spin box formats its value through this, so the reset button compares values as the spin box shows them.
		const TSharedRef<TDefaultNumericTypeInterface<float>> NumberFormat = MakeShared<TDefaultNumericTypeInterface<float>>();

		Content.ValueWidget = SNew(SSpinBox<float>)
			.Style(SpinBoxStyle ? SpinBoxStyle : &FCoreStyle::Get().GetWidgetStyle<FSpinBoxStyle>("SpinBox"))
			.TypeInterface(NumberFormat)
			.MinDesiredWidth(SpinBoxMinWidth)
			.MinValue(MinValue)
			.MaxValue(MaxValue)
			.MinSliderValue(MinValue)
			.MaxSliderValue(MaxValue)
			.Delta(Delta)
			.AlwaysUsesDeltaSnap(true)
			.MinFractionalDigits(MinFractionalDigits)
			.MaxFractionalDigits(MaxFractionalDigits)
			.EnableWheel(!OnValueCommitted.IsBound())
			.Value(Value)
			.OnValueChanged(OnValueChanged)
			.OnValueCommitted(OnValueCommitted);

		// Held to the current bounds, as the spin box holds the values it commits, since both can change while the menu is open.
		const auto GetBoundedResetValue = [ResetValue, MinValue, MaxValue]() -> TOptional<float>
		{
			const TOptional<float> Reset = ResetValue.Get();

			if (!Reset.IsSet())
			{
				return Reset;
			}

			return FMath::Clamp(Reset.GetValue(), MinValue.Get().Get(TNumericLimits<float>::Lowest()), MaxValue.Get().Get(TNumericLimits<float>::Max()));
		};

		// Values that show the same in the spin box count as the reset value.
		// An OnReset can move other values to reach a reset value outside the current bounds, so it is compared as given.
		Content.CanReset = TAttribute<bool>::CreateLambda([Value, ResetValue, OnReset, GetBoundedResetValue, NumberFormat]()
		{
			const TOptional<float> Reset = OnReset.IsBound() ? ResetValue.Get() : GetBoundedResetValue();

			return Reset.IsSet() && NumberFormat->ToString(Value.Get()) != NumberFormat->ToString(Reset.GetValue());
		});

		Content.OnReset = FSimpleDelegate::CreateLambda([OnValueChanged, OnEditFinished, OnReset, GetBoundedResetValue]()
		{
			if (OnReset.IsBound())
			{
				OnReset.Execute();
				OnEditFinished.ExecuteIfBound();

				return;
			}

			const TOptional<float> Reset = GetBoundedResetValue();

			if (Reset.IsSet())
			{
				OnValueChanged.ExecuteIfBound(Reset.GetValue());
				OnEditFinished.ExecuteIfBound();
			}
		});

		AddValueRow(Content, InParams.ToolTip, InLayout, OutMenuBuilder);
	}

	void AddCheckBoxMenuEntry(const FAudioToolkitCheckBoxMenuEntryParams& InParams, FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout)
	{
		using namespace AudioToolkitMenuEntryHelpersPrivate;

		TAttribute<bool> IsChecked = InParams.IsChecked;
		TDelegate<void(bool)> OnCheckedChanged = InParams.OnCheckedChanged;
		HoldUnboundValue(IsChecked, OnCheckedChanged);

		const TAttribute<TOptional<bool>> ResetValue = InParams.ResetValue;

		FRowContent Content;
		Content.Label = InParams.Label;
		Content.GutterWidget = MakeGutterCheckBox(IsChecked);

		Content.CanReset = TAttribute<bool>::CreateLambda([IsChecked, ResetValue]()
		{
			const TOptional<bool> Reset = ResetValue.Get();

			return Reset.IsSet() && IsChecked.Get() != Reset.GetValue();
		});

		Content.OnReset = FSimpleDelegate::CreateLambda([OnCheckedChanged, ResetValue]()
		{
			const TOptional<bool> Reset = ResetValue.Get();

			if (Reset.IsSet())
			{
				OnCheckedChanged.ExecuteIfBound(Reset.GetValue());
			}
		});

		const FSimpleDelegate OnClicked = FSimpleDelegate::CreateLambda([IsChecked, OnCheckedChanged]()
		{
			OnCheckedChanged.ExecuteIfBound(!IsChecked.Get());
		});

		if (!bAlignContextMenuRows)
		{
			// The menu's default layout: its own toggle entry, with the label and the reset button as the entry's content.
			const FUIAction ToggleAction(
				FExecuteAction::CreateLambda([OnClicked]() { OnClicked.ExecuteIfBound(); }),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda([IsChecked]() { return IsChecked.Get(); }));

			const TSharedRef<SWidget> EntryContent = SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.TextStyle(FCoreStyle::Get(), "Menu.Label")
					.Text(InParams.Label)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(ResetButtonPadding, 0.0f, DefaultLayoutWidgetRowRightInset, 0.0f)
				[
					MakeResetButton(Content.CanReset, Content.OnReset)
				];

			OutMenuBuilder.AddMenuEntry(ToggleAction, EntryContent, NAME_None, InParams.ToolTip, EUserInterfaceActionType::ToggleButton);

			return;
		}

		AddClickableRow(Content, InParams.ToolTip, OnClicked, InLayout, OutMenuBuilder);
	}

	void AddChoiceMenuEntry(const FAudioToolkitChoiceMenuEntryParams& InParams, FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout)
	{
		using namespace AudioToolkitMenuEntryHelpersPrivate;

		TAttribute<int32> SelectedIndex = InParams.SelectedIndex;
		TDelegate<void(int32)> OnSelected = InParams.OnSelected;
		HoldUnboundValue(SelectedIndex, OnSelected);

		// The editor's segmented buttons, one per option, spread across the control column.
		const TSharedRef<SSegmentedControl<int32>> OptionButtons = SNew(SSegmentedControl<int32>)
			.UniformPadding(OptionButtonPadding)
			.Value(SelectedIndex)
			.OnValueChanged(SSegmentedControl<int32>::FOnValueChanged::CreateLambda([OnSelected](const int32 InIndex)
			{
				OnSelected.ExecuteIfBound(InIndex);
			}));

		for (int32 Index = 0; Index < InParams.Options.Num(); ++Index)
		{
			constexpr bool bRebuildChildren = false;

			OptionButtons->AddSlot(Index, bRebuildChildren)
				.Text(InParams.Options[Index]);
		}

		OptionButtons->RebuildChildren();

		FRowContent Content;
		Content.Label = InParams.Label;
		Content.ValueWidget = OptionButtons;
		SetChoiceReset(Content, SelectedIndex, OnSelected, InParams.ResetIndex);

		AddValueRow(Content, InParams.ToolTip, InLayout, OutMenuBuilder);
	}

	void AddChoiceSubMenuEntry(const FAudioToolkitChoiceMenuEntryParams& InParams, FMenuBuilder& OutMenuBuilder, const FAudioToolkitContextMenuLayoutSettings& InLayout, const TAttribute<EVisibility>& InVisibility)
	{
		using namespace AudioToolkitMenuEntryHelpersPrivate;

		TAttribute<int32> SelectedIndex = InParams.SelectedIndex;
		TDelegate<void(int32)> OnSelected = InParams.OnSelected;
		HoldUnboundValue(SelectedIndex, OnSelected);

		const TArray<FText> Options = InParams.Options;

		// One entry per option, checked while it is selected, as the AudioWidgets analyzers' submenus list them.
		const FNewMenuDelegate BuildOptions = FNewMenuDelegate::CreateLambda([Options, SelectedIndex, OnSelected](FMenuBuilder& OutSubMenuBuilder)
		{
			for (int32 Index = 0; Index < Options.Num(); ++Index)
			{
				const FUIAction SelectAction(
					FExecuteAction::CreateLambda([OnSelected, Index]() { OnSelected.ExecuteIfBound(Index); }),
					FCanExecuteAction(),
					FIsActionChecked::CreateLambda([SelectedIndex, Index]() { return SelectedIndex.Get() == Index; }));

				OutSubMenuBuilder.AddMenuEntry(Options[Index], FText::GetEmpty(), FSlateIcon(), SelectAction, NAME_None, EUserInterfaceActionType::ToggleButton);
			}
		});

		// The label alone, as the AudioWidgets analyzers show these rows; the options are in the submenu.
		FRowContent Content;
		Content.Label = InParams.Label;
		SetChoiceReset(Content, SelectedIndex, OnSelected, InParams.ResetIndex);

		// The menu's search finds the row by the first text block in its entry widget, which is the label.
		FMenuEntryParams EntryParams;
		EntryParams.LabelOverride = InParams.Label;
		EntryParams.ToolTipOverride = InParams.ToolTip;
		EntryParams.EntryBuilder = BuildOptions;
		EntryParams.bIsSubMenu = true;
		EntryParams.Visibility = InVisibility;
		EntryParams.bShouldCloseWindowAfterMenuSelection = OutMenuBuilder.GetMultiBox()->ShouldCloseWindowAfterMenuSelection();

		if (!bAlignContextMenuRows)
		{
			// The menu's default layout: its own submenu entry, with the label and the reset button as the entry's content.
			EntryParams.EntryWidget = SNew(SHorizontalBox)

				// Label
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.TextStyle(FCoreStyle::Get(), MenuLabelStyleName)
					.Text(InParams.Label)
				]

				// Reset button
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(ResetButtonPadding, 0.0f, 0.0f, 0.0f)
				[
					MakeResetButton(Content.CanReset, Content.OnReset)
				];

			OutMenuBuilder.AddMenuEntry(EntryParams);

			return;
		}

		// The menu puts its check box column, padded like the gutter and the label's left side, before the entry widget and the submenu arrow after it.
		// The gutter fill makes up the rest of the gutter width, so the label lines up with the other rows' labels.
		TSharedPtr<SBox> GutterFill;

		const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox)

			// Gutter fill
			+ SHorizontalBox::Slot()
			.AutoWidth()
			[
				SAssignNew(GutterFill, SBox)
			];

		const TSharedRef<FSectionLabelColumn> LabelColumn = MakeShared<FSectionLabelColumn>(FSectionLabelColumn{ .Width = InLayout.LabelWidth });
		const FMargin LabelPaddingAfterMenuColumn(0.0f, LabelPadding.Top, LabelPadding.Right, LabelPadding.Bottom);

		AddColumnsAfterGutter(*Row, Content, LabelColumn, InLayout, LabelPaddingAfterMenuColumn);

		// The check box column is the first widget beside the entry widget, as wide as the widest check box the menu shows.
		GutterFill->SetWidthOverride(TAttribute<FOptionalSize>::CreateLambda([WeakRow = TWeakPtr<SWidget>(Row)]() -> FOptionalSize
		{
			const TSharedPtr<SWidget> PinnedRow = WeakRow.Pin();
			const TSharedPtr<SWidget> RowParent = PinnedRow.IsValid() ? PinnedRow->GetParentWidget() : nullptr;
			FChildren* const Columns = RowParent.IsValid() ? RowParent->GetChildren() : nullptr;

			if (Columns == nullptr || Columns->Num() < 2 || Columns->GetChildAt(0) == PinnedRow.ToSharedRef())
			{
				return GutterWidth;
			}

			return FMath::Max(0.0f, GutterWidth - Columns->GetChildAt(0)->GetDesiredSize().X);
		}));

		EntryParams.EntryWidget = Row;

		OutMenuBuilder.AddMenuEntry(EntryParams);
	}

	void AddSubMenuEntry(const FText& InLabel, const FNewMenuDelegate& InSubMenu, FMenuBuilder& OutMenuBuilder)
	{
		using namespace AudioToolkitMenuEntryHelpersPrivate;

		constexpr bool bOpenSubMenuOnClick = false;
		const bool bCloseWindowAfterMenuSelection = OutMenuBuilder.GetMultiBox()->ShouldCloseWindowAfterMenuSelection();

		if (!bAlignContextMenuRows)
		{
			OutMenuBuilder.AddSubMenu(InLabel, FText::GetEmpty(), InSubMenu, bOpenSubMenuOnClick, FSlateIcon(), bCloseWindowAfterMenuSelection);

			return;
		}

		// The menu gives its own entries a check box column only while one of them has a check box, which a menu built from
		// these rows does not; the label is inset by the rows' gutter instead, to line up with their labels.
		OutMenuBuilder.AddSubMenu(
			SNew(SBox)
			.Padding(GutterWidth, 0.0f, 0.0f, 0.0f)
			[
				SNew(STextBlock)
				.TextStyle(FCoreStyle::Get(), MenuLabelStyleName)
				.Text(InLabel)
			],
			InSubMenu,
			bOpenSubMenuOnClick,
			bCloseWindowAfterMenuSelection);
	}

	void PushContextMenu(const TSharedRef<SWidget>& InOwner, const FPointerEvent& InMouseEvent, const TSharedRef<SWidget>& InMenu)
	{
		const FWidgetPath WidgetPath = InMouseEvent.GetEventPath() ? *InMouseEvent.GetEventPath() : FWidgetPath();

		FSlateApplication::Get().PushMenu(
			InOwner,
			WidgetPath,
			InMenu,
			InMouseEvent.GetScreenSpacePosition(),
			FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
	}
}

#undef LOCTEXT_NAMESPACE
