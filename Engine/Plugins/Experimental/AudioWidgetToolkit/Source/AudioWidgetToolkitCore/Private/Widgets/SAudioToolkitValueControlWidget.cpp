// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SAudioToolkitValueControlWidget.h"

#include "Containers/Array.h"
#include "DataProviders/AudioToolkitValueProvider.h"
#include "Framework/Application/MenuStack.h"
#include "Framework/Application/SlateApplication.h"
#include "InputCoreTypes.h"
#include "Layout/WidgetPath.h"
#include "Widgets/SAudioToolkitFillWidget.h"
#include "Widgets/SAudioToolkitValueTextWidget.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::Audio::WidgetToolkit
{
	namespace SAudioToolkitValueControlWidgetPrivate
	{
		// Gap between the interactive element and the label, in slate units.
		constexpr float LabelPadding = 3.0f;

		// Wheel travel per notch on a continuous control, in normalized units, before the modifier multiplier; discrete controls move grid steps instead.
		constexpr float ContinuousWheelStep = 0.01f;

		bool IsSameNormalizedValue(float InValueA, float InValueB)
		{
			// Absorbs the few-ULP drift of a dB/Hz round trip, so two controls wired to each other settle instead of
			// re-publishing forever, while staying far below a pixel of travel.
			constexpr float ChangeTolerance = 1.0e-6f;

			return FMath::IsNearlyEqual(InValueA, InValueB, ChangeTolerance);
		}
	}

	void SAudioToolkitValueControlWidget::ConstructValueControl(const FValueControlArgs& InArgs, const TSharedRef<SWidget>& InInteractiveWidget)
	{
		OnValueChanged       = InArgs.OnValueChanged;
		OnValueCommitted     = InArgs.OnValueCommitted;
		OnMouseCaptureBegin  = InArgs.OnMouseCaptureBegin;
		OnMouseCaptureEnd    = InArgs.OnMouseCaptureEnd;
		OnResetToDefault     = InArgs.OnResetToDefault;
		OnContextMenuOpening = InArgs.OnContextMenuOpening;

		// A bound value is polled every frame; otherwise there is nothing to tick.
		ValueAttribute = InArgs.Value;
		SetCanTick(ValueAttribute.IsBound());

		// Created before the derived SetSettings. An injected provider outlives this widget, so
		// registrations on it survive Slate rebuilds.
		ValueProvider = InArgs.ValueProvider.IsValid() ? InArgs.ValueProvider : MakeShared<TAudioToolkitValueProvider<float>>();

		InteractiveWidget = InInteractiveWidget;

		BackgroundFill = SNew(SAudioToolkitFillWidget)
			.Color(InArgs.BackgroundColor)
			.Visibility(EVisibility::HitTestInvisible);

		// Collapsed until a settings push supplies a title.
		TitleText = SNew(STextBlock)
			.Visibility(EVisibility::Collapsed);

		ValueLabel = SNew(SAudioToolkitValueTextWidget)
			.ValueText(InArgs.ValueText)
			.OnValueCommitted(this, &SAudioToolkitValueControlWidget::HandleTextCommitted)
			.OnValueTextCommitted(InArgs.OnValueTextCommitted);

		// The label cannot decide hover-only visibility itself: a Hidden widget is not hit-testable, so it
		// could never become hovered again. This always-visible owner evaluates it instead.
		ValueLabel->SetVisibility(MakeAttributeSP(this, &SAudioToolkitValueControlWidget::GetLabelVisibility));

		// Bound colors assigned here survive the SetBehaviorSettings pushes; constants belong in the settings.
		BehaviorSettings.TitleColor     = InArgs.TitleColor;
		BehaviorSettings.LabelTextColor = InArgs.LabelTextColor;
	}

	void SAudioToolkitValueControlWidget::SetBehaviorSettings(const FAudioToolkitValueControlBehaviorSettingsSlate& InBehaviorSettings)
	{
		// A caller-bound text color survives the push; otherwise the incoming settings decide.
		const TAttribute<FSlateColor> PreviousTitleColor     = BehaviorSettings.TitleColor;
		const TAttribute<FSlateColor> PreviousLabelTextColor = BehaviorSettings.LabelTextColor;

		BehaviorSettings = InBehaviorSettings;

		if (PreviousTitleColor.IsBound())
		{
			BehaviorSettings.TitleColor = PreviousTitleColor;
		}

		if (PreviousLabelTextColor.IsBound())
		{
			BehaviorSettings.LabelTextColor = PreviousLabelTextColor;
		}

		Mapper.Configure(BehaviorSettings.Mapping, BehaviorSettings.Range, BehaviorSettings.ValueStepSize, BehaviorSettings.CurveExponent);
		OnMappingChanged(Mapper);

		RebuildLayout();

		TitleText->SetText(BehaviorSettings.Title);
		TitleText->SetFont(ValueControlSettingsUtils::ResolveTextFont(BehaviorSettings.TitleFont));
		TitleText->SetColorAndOpacity(BehaviorSettings.TitleColor);
		TitleText->SetVisibility(BehaviorSettings.Title.IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible);

		ValueLabel->SetUnitsText(BehaviorSettings.UnitsText);
		ValueLabel->SetValueTextReadOnly(BehaviorSettings.bLabelReadOnly);
		ValueLabel->SetBackgroundColor(BehaviorSettings.LabelBackgroundColor);
		ValueLabel->SetPadding(BehaviorSettings.LabelPadding);
		ValueLabel->SetTextColor(BehaviorSettings.LabelTextColor);
		ValueLabel->SetTextFont(ValueControlSettingsUtils::ResolveTextFont(BehaviorSettings.LabelFont));

		RefreshLabelGridAndValue();
	}

	void SAudioToolkitValueControlWidget::SetBackground(const FAudioToolkitFillPainterSettings& InFill, float InCornerRadius, const FMargin& InPadding)
	{
		BackgroundFill->SetFillPainterSettings(InFill);
		BackgroundFill->SetCornerRadius(InCornerRadius);

		BackgroundPadding = InPadding;

		RebuildLayout();
	}

	void SAudioToolkitValueControlWidget::SetBackgroundAnimated(bool bInAnimated)
	{
		BackgroundFill->SetAnimatedFill(bInAnimated);
	}

	void SAudioToolkitValueControlWidget::SetInitialValue(float InNormalizedValue)
	{
		ApplyNormalizedValue(ValueAttribute.IsSet() ? ValueAttribute.Get() : InNormalizedValue, EValueSetSource::Programmatic);

		// The one unconditional publish: publishes were held until now, and an injected provider must
		// reflect this widget's value even when it matches the default.
		bValueInitialized = true;
		ValueProvider->Publish(CurrentNormalizedValue);
	}

	void SAudioToolkitValueControlWidget::SetValue(float InNormalizedValue)
	{
		ApplyNormalizedValue(InNormalizedValue, EValueSetSource::Programmatic);
	}

	float SAudioToolkitValueControlWidget::GetValue() const
	{
		return CurrentNormalizedValue;
	}

	void SAudioToolkitValueControlWidget::SetOutputValue(float InOutputValue)
	{
		ApplyNormalizedValue(Mapper.ToNormalized(InOutputValue), EValueSetSource::Programmatic);
	}

	float SAudioToolkitValueControlWidget::GetOutputValue() const
	{
		return CurrentOutputValue;
	}

	void SAudioToolkitValueControlWidget::SetCustomMapping(TFunction<float(float)> InMappingFunction)
	{
		Mapper.SetCustomMapping(MoveTemp(InMappingFunction));
		OnMappingChanged(Mapper);

		// In Custom mapping the mapping function defines the value range, so the label grid, width, and
		// displayed value follow it.
		RefreshLabelGridAndValue();
	}

	int32 SAudioToolkitValueControlWidget::GetStepIndex() const
	{
		return Mapper.GetStepIndex(CurrentOutputValue);
	}

	void SAudioToolkitValueControlWidget::SetStepIndex(int32 InStepIndex)
	{
		ApplyNormalizedValue(Mapper.ToNormalized(Mapper.GetValueForStepIndex(InStepIndex)), EValueSetSource::Programmatic);
	}

	int32 SAudioToolkitValueControlWidget::GetNumSteps() const
	{
		return Mapper.GetNumSteps();
	}

	TSharedRef<IAudioDataValueProvider<float>> SAudioToolkitValueControlWidget::GetValueProvider() const
	{
		return ValueProvider.ToSharedRef();
	}

	void SAudioToolkitValueControlWidget::Tick(const FGeometry& InAllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		using namespace SAudioToolkitValueControlWidgetPrivate;

		// Only a changed reading is applied, so an idle bound control does not repaint or re-render its readout every frame.
		const float BoundNormalizedValue = ValueAttribute.Get();

		if (!IsSameNormalizedValue(Mapper.ToNormalized(Mapper.ToValue(BoundNormalizedValue)), CurrentNormalizedValue))
		{
			ApplyNormalizedValue(BoundNormalizedValue, EValueSetSource::Programmatic);
		}
	}

	FReply SAudioToolkitValueControlWidget::OnMouseButtonDown(const FGeometry& InMyGeometry, const FPointerEvent& InMouseEvent)
	{
		// Claimed so the parent (a list row, a right-drag scroll) never sees the press the menu opens on.
		if (IsContextMenuClick(InMouseEvent))
		{
			return FReply::Handled();
		}

		return SCompoundWidget::OnMouseButtonDown(InMyGeometry, InMouseEvent);
	}

	FReply SAudioToolkitValueControlWidget::OnMouseButtonUp(const FGeometry& InMyGeometry, const FPointerEvent& InMouseEvent)
	{
		if (IsContextMenuClick(InMouseEvent))
		{
			const TSharedPtr<SWidget> MenuContent = OnContextMenuOpening.Execute();

			if (MenuContent.IsValid())
			{
				const FWidgetPath WidgetPath = InMouseEvent.GetEventPath() ? *InMouseEvent.GetEventPath() : FWidgetPath();

				FSlateApplication::Get().PushMenu(AsShared(), WidgetPath, MenuContent.ToSharedRef(), InMouseEvent.GetScreenSpacePosition(), FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
			}

			return FReply::Handled();
		}

		return SCompoundWidget::OnMouseButtonUp(InMyGeometry, InMouseEvent);
	}

	bool SAudioToolkitValueControlWidget::ApplyNormalizedValue(float InRawNormalizedValue, EValueSetSource InSource)
	{
		using namespace SAudioToolkitValueControlWidgetPrivate;

		const float NewOutputValue    = Mapper.ToValue(InRawNormalizedValue);
		const float SnappedNormalized = Mapper.ToNormalized(NewOutputValue);

		// The output value is a function of the normalized one, so the normalized comparison alone detects a change.
		const bool bChanged = !IsSameNormalizedValue(SnappedNormalized, CurrentNormalizedValue);

		CurrentOutputValue     = NewOutputValue;
		CurrentNormalizedValue = SnappedNormalized;

		SetElementNormalizedValue(SnappedNormalized);
		ValueLabel->SetValue(NewOutputValue);

		if (bChanged)
		{
			// Published for every source once initialized (held before SetInitialValue); an unchanged value
			// publishes nothing, so bidirectional control-to-control wiring converges after one snap instead of ping-ponging.
			if (bValueInitialized)
			{
				ValueProvider->Publish(SnappedNormalized);
			}

			// Read back rather than the local: a receiver wired back to this widget may have changed it during Publish.
			if (InSource == EValueSetSource::Interaction)
			{
				OnValueChanged.ExecuteIfBound(CurrentNormalizedValue);
			}
		}

		return bChanged;
	}

	void SAudioToolkitValueControlWidget::RebuildLayout()
	{
		using namespace SAudioToolkitValueControlWidgetPrivate;

		// The layout depends only on these four inputs, so matching values keep the built slots as they are.
		const EOrientation Orientation = LayoutOrientation.Get();
		const EAudioToolkitValueControlLabelPosition LabelPosition = BehaviorSettings.LabelPosition;
		const EAudioToolkitValueControlLabelPosition TitlePosition = BehaviorSettings.TitlePosition;

		if (BuiltLayoutOrientation == Orientation && BuiltLabelPosition == LabelPosition && BuiltTitlePosition == TitlePosition && BuiltBackgroundPadding == BackgroundPadding)
		{
			return;
		}

		BuiltLayoutOrientation = Orientation;
		BuiltLabelPosition     = LabelPosition;
		BuiltTitlePosition     = TitlePosition;
		BuiltBackgroundPadding = BackgroundPadding;

		const bool bVertical   = Orientation == Orient_Vertical;
		const bool bLabelFirst = LabelPosition == EAudioToolkitValueControlLabelPosition::Head;
		const bool bTitleFirst = TitlePosition == EAudioToolkitValueControlLabelPosition::Head;

		// The title and the label on each side of the element, in layout order; on a shared side the title sits next to the
		// element. A collapsed title or label takes no space, padding included.
		TArray<TSharedRef<SWidget>, TInlineAllocator<2>> HeadWidgets;
		TArray<TSharedRef<SWidget>, TInlineAllocator<2>> TailWidgets;

		if (bLabelFirst)
		{
			HeadWidgets.Add(ValueLabel.ToSharedRef());
		}

		if (bTitleFirst)
		{
			HeadWidgets.Add(TitleText.ToSharedRef());
		}
		else
		{
			TailWidgets.Add(TitleText.ToSharedRef());
		}

		if (!bLabelFirst)
		{
			TailWidgets.Add(ValueLabel.ToSharedRef());
		}

		TSharedPtr<SWidget> Content;

		if (bVertical)
		{
			const TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);

			for (const TSharedRef<SWidget>& HeadWidget : HeadWidgets)
			{
				// Title or label (above)
				Box->AddSlot()
				.AutoHeight()
				.HAlign(HAlign_Center)
				.Padding(0.0f, 0.0f, 0.0f, LabelPadding)
				[
					HeadWidget
				];
			}

			// Interactive element
			Box->AddSlot()
			.FillHeight(1.0f)
			.HAlign(HAlign_Fill)
			[
				InteractiveWidget.ToSharedRef()
			];

			for (const TSharedRef<SWidget>& TailWidget : TailWidgets)
			{
				// Title or label (below)
				Box->AddSlot()
				.AutoHeight()
				.HAlign(HAlign_Center)
				.Padding(0.0f, LabelPadding, 0.0f, 0.0f)
				[
					TailWidget
				];
			}

			Content = Box;
		}
		else
		{
			const TSharedRef<SHorizontalBox> Box = SNew(SHorizontalBox);

			for (const TSharedRef<SWidget>& HeadWidget : HeadWidgets)
			{
				// Title or label (left)
				Box->AddSlot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, LabelPadding, 0.0f)
				[
					HeadWidget
				];
			}

			// Interactive element
			Box->AddSlot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Fill)
			[
				InteractiveWidget.ToSharedRef()
			];

			for (const TSharedRef<SWidget>& TailWidget : TailWidgets)
			{
				// Title or label (right)
				Box->AddSlot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(LabelPadding, 0.0f, 0.0f, 0.0f)
				[
					TailWidget
				];
			}

			Content = Box;
		}

		ChildSlot
		[
			// Background and content layers
			SNew(SOverlay)

			// Background, behind the element and the label
			+ SOverlay::Slot()
			[
				BackgroundFill.ToSharedRef()
			]

			// Element and label
			+ SOverlay::Slot()
			.Padding(BackgroundPadding)
			[
				Content.ToSharedRef()
			]
		];
	}

	void SAudioToolkitValueControlWidget::RefreshLabelGridAndValue()
	{
		const FAudioToolkitValueRange EffectiveRange = Mapper.GetEffectiveRange();

		ValueLabel->SetStepSize(BehaviorSettings.ValueStepSize, EffectiveRange.Start);
		ValueLabel->UpdateWidthForRange(EffectiveRange);

		// Re-derive the displayed value under the current mapping, range, and grid.
		ApplyNormalizedValue(CurrentNormalizedValue, EValueSetSource::Programmatic);
	}

	void SAudioToolkitValueControlWidget::HandleDragStarted()
	{
		bDragInProgress = true;
		DragStartNormalizedValue = CurrentNormalizedValue;

		OnMouseCaptureBegin.ExecuteIfBound();
	}

	void SAudioToolkitValueControlWidget::HandleDragged(float InRawNormalizedValue)
	{
		ApplyNormalizedValue(InRawNormalizedValue, EValueSetSource::Interaction);
	}

	void SAudioToolkitValueControlWidget::HandleDragFinished()
	{
		bDragInProgress = false;

		if (CurrentNormalizedValue != DragStartNormalizedValue)
		{
			OnValueCommitted.ExecuteIfBound(CurrentNormalizedValue);
		}

		OnMouseCaptureEnd.ExecuteIfBound();
	}

	void SAudioToolkitValueControlWidget::HandleResetRequested()
	{
		if (!IsEnabled())
		{
			return;
		}

		if (OnResetToDefault.IsBound())
		{
			OnResetToDefault.Execute();
		}
		else if (BehaviorSettings.ResetValue.IsSet())
		{
			if (ApplyNormalizedValue(Mapper.ToNormalized(BehaviorSettings.ResetValue.GetValue()), EValueSetSource::Interaction))
			{
				OnValueCommitted.ExecuteIfBound(CurrentNormalizedValue);
			}
		}
	}

	bool SAudioToolkitValueControlWidget::HandleWheel(float InWheelDelta, float InStepMultiplier)
	{
		using namespace SAudioToolkitValueControlWidgetPrivate;

		if (!BehaviorSettings.bWheelEnabled)
		{
			return false;
		}

		// Gesture events can arrive with a zero delta; without this, the discrete branch would step down.
		if (InWheelDelta == 0.0f)
		{
			return true;
		}

		bool bChanged = false;

		if (Mapper.IsDiscrete())
		{
			// Grid steps per notch: the coarse (Shift) multiplier scales the step count; fine cannot go below one step.
			const int32 StepsPerNotch = FMath::Max(1, FMath::RoundToInt(InStepMultiplier));
			const int32 Direction = InWheelDelta > 0.0f ? 1 : -1;
			const int32 TargetStepIndex = GetStepIndex() + Direction * StepsPerNotch;
			const float TargetValue = Mapper.GetValueForStepIndex(TargetStepIndex);

			bChanged = ApplyNormalizedValue(Mapper.ToNormalized(TargetValue), EValueSetSource::Interaction);
		}
		else
		{
			bChanged = ApplyNormalizedValue(CurrentNormalizedValue + FMath::Sign(InWheelDelta) * ContinuousWheelStep * InStepMultiplier, EValueSetSource::Interaction);
		}

		if (bChanged)
		{
			OnValueCommitted.ExecuteIfBound(CurrentNormalizedValue);
		}

		return true;
	}

	void SAudioToolkitValueControlWidget::HandleTextCommitted(float InTypedValue)
	{
		if (ApplyNormalizedValue(Mapper.ToNormalized(InTypedValue), EValueSetSource::Interaction))
		{
			OnValueCommitted.ExecuteIfBound(CurrentNormalizedValue);
		}
	}

	bool SAudioToolkitValueControlWidget::IsContextMenuClick(const FPointerEvent& InMouseEvent) const
	{
		return InMouseEvent.GetEffectingButton() == EKeys::RightMouseButton && OnContextMenuOpening.IsBound() && IsEnabled();
	}

	EVisibility SAudioToolkitValueControlWidget::GetLabelVisibility() const
	{
		if (!BehaviorSettings.ShowLabel.Get(true))
		{
			return EVisibility::Collapsed;
		}
		else if (BehaviorSettings.ShowLabelOnlyOnHover.Get(false) && !IsHovered() && !bDragInProgress && !ValueLabel->HasFocusedDescendants())
		{
			// Hidden, not collapsed, so the layout stays stable while hovering toggles. The drag flag keeps
			// the label up while a drag wanders outside the widget's bounds; a capture query on the element
			// would miss captures held by a descendant (the knob's dial inside its overlay). The focus check
			// keeps it up while the user types into it.
			return EVisibility::Hidden;
		}

		return EVisibility::Visible;
	}
}
