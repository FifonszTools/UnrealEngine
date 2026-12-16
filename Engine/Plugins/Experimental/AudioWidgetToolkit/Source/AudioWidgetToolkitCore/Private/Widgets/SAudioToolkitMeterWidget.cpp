// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SAudioToolkitMeterWidget.h"

#include "CoreGlobals.h"
#include "DataProviders/AudioToolkitValueProvider.h"
#include "DSP/Dsp.h"
#include "Layout/ArrangedChildren.h"
#include "Misc/AssertionMacros.h"
#include "WidgetInterfaces/IAudioToolkitProceduralFill.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/SAudioToolkitFillWidget.h"
#include "Widgets/SAudioToolkitMeterBarWidget.h"
#include "Widgets/SAudioToolkitRulerWidget.h"
#include "Widgets/SAudioToolkitValueTextWidget.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::Audio::WidgetToolkit
{
	namespace SAudioToolkitMeterWidgetPrivate
	{
		// Gap between a bar and its readout, in slate units.
		constexpr float LabelPadding = 6.0f;

		// Centers its content on its own geometry, letting it overflow by up to OverflowRoom on each side when it does
		// not fit, so a readout wider than a thin bar spills over the ruler instead of being squeezed to the bar width.
		class SMeterReadoutPanel : public SCompoundWidget
		{
		public:
			SLATE_BEGIN_ARGS(SMeterReadoutPanel) {}
				SLATE_ATTRIBUTE(FMargin, OverflowRoom)
				SLATE_DEFAULT_SLOT(FArguments, Content)
			SLATE_END_ARGS()

			void Construct(const FArguments& InArgs)
			{
				OverflowRoom = InArgs._OverflowRoom;

				ChildSlot
				[
					InArgs._Content.Widget
				];
			}

			// SWidget interface overrides
			// Reports only the extent the overflow room cannot absorb, so a readout wider than a thin bar does not widen the bar's cell.
			virtual FVector2D ComputeDesiredSize(float InLayoutScaleMultiplier) const override
			{
				const FMargin Room = OverflowRoom.Get(FMargin(0.0f));
				const FVector2D ContentSize = SCompoundWidget::ComputeDesiredSize(InLayoutScaleMultiplier);

				return FVector2D(FMath::Max(ContentSize.X - Room.Left - Room.Right, 0.0), FMath::Max(ContentSize.Y - Room.Top - Room.Bottom, 0.0));
			}

			virtual void OnArrangeChildren(const FGeometry& InAllottedGeometry, FArrangedChildren& OutArrangedChildren) const override
			{
				const TSharedRef<SWidget>& Content = ChildSlot.GetWidget();

				if (!OutArrangedChildren.Accepts(Content->GetVisibility()))
				{
					return;
				}

				const FMargin Room = OverflowRoom.Get(FMargin(0.0f));
				const FVector2f LocalSize = InAllottedGeometry.GetLocalSize();
				const FVector2f ContentDesiredSize = Content->GetDesiredSize();
				const FSpan Horizontal = CenterWithOverflow(static_cast<float>(ContentDesiredSize.X), static_cast<float>(LocalSize.X), Room.Left, Room.Right);
				const FSpan Vertical = CenterWithOverflow(static_cast<float>(ContentDesiredSize.Y), static_cast<float>(LocalSize.Y), Room.Top, Room.Bottom);

				OutArrangedChildren.AddWidget(InAllottedGeometry.MakeChild(Content, FVector2f(Horizontal.Size, Vertical.Size), FSlateLayoutTransform(FVector2f(Horizontal.Offset, Vertical.Offset))));
			}

		private:
			struct FSpan
			{
				float Offset = 0.0f;
				float Size   = 0.0f;
			};

			// Shrinks the extent only past the available length plus both rooms, then shifts it off center only as far
			// as needed to stay within them.
			static FSpan CenterWithOverflow(float InDesiredSize, float InAvailableSize, float InLeadingRoom, float InTrailingRoom)
			{
				const float Size = FMath::Min(InDesiredSize, InAvailableSize + InLeadingRoom + InTrailingRoom);
				const float CenteredOffset = 0.5f * (InAvailableSize - Size);

				return FSpan{
					.Offset = FMath::Clamp(CenteredOffset, -InLeadingRoom, InAvailableSize + InTrailingRoom - Size),
					.Size   = Size };
			}

			TAttribute<FMargin> OverflowRoom;
		};

		float SanitizeNormalizedValue(float InNormalizedValue)
		{
			return FMath::IsFinite(InNormalizedValue) ? FMath::Clamp(InNormalizedValue, 0.0f, 1.0f) : 0.0f;
		}

		// The level is linear amplitude: Decibels reads it in dB, so -60 dBFS shows -60; other mappings take it as the bar's travel.
		// Never snapped to the step grid: a meter shows the measured level, so only its readouts round to the grid.
		float LevelToNormalized(const FAudioToolkitValueMapper& InMapper, float InLevel)
		{
			return InMapper.GetMapping() == EAudioToolkitValueMapping::Decibels ? InMapper.ToNormalizedContinuous(::Audio::ConvertToDecibels(InLevel)) : InLevel;
		}

		// Inverse of LevelToNormalized for a value typed into the readout, clamped and snapped to the range first.
		float ValueToLevel(const FAudioToolkitValueMapper& InMapper, float InValue)
		{
			const float Normalized = InMapper.ToNormalized(InValue);

			return InMapper.GetMapping() == EAudioToolkitValueMapping::Decibels ? ::Audio::ConvertToLinear(InMapper.ToValue(Normalized)) : Normalized;
		}

		// Copies the sanitized values into the stored ones, as many as both hold.
		void CopySanitizedValues(TConstArrayView<float> InValues, TArray<float>& OutValues)
		{
			const int32 NumValues = FMath::Min(InValues.Num(), OutValues.Num());

			for (int32 Index = 0; Index < NumValues; ++Index)
			{
				OutValues[Index] = SanitizeNormalizedValue(InValues[Index]);
			}
		}

		// Copies the sanitized values like CopySanitizedValues and silences the stored ones past them.
		void CopySanitizedValuesSilencingRest(TConstArrayView<float> InValues, TArray<float>& OutValues)
		{
			CopySanitizedValues(InValues, OutValues);

			for (int32 Index = InValues.Num(); Index < OutValues.Num(); ++Index)
			{
				OutValues[Index] = 0.0f;
			}
		}
	}

	void SAudioToolkitMeterWidget::Construct(const FArguments& InArgs)
	{
		OnValueCommitted = InArgs._OnValueCommitted;
		OnBarPositionsChanged = InArgs._OnBarPositionsChanged;

		// An injected provider outlives this widget, so registrations on it survive Slate rebuilds.
		ValueProvider = InArgs._ValueProvider.IsValid() ? InArgs._ValueProvider : MakeShared<TAudioToolkitValueProvider<float>>();

		BackgroundFill = SNew(SAudioToolkitFillWidget)
			.Visibility(EVisibility::HitTestInvisible);

		Ruler = SNew(SAudioToolkitRulerWidget);

		TitleText = SNew(STextBlock);

		// Stored before the settings push, so it styles and lays out every channel once.
		StoreChannels(InArgs._Channels);

		SetSettings(InArgs._Settings);
	}

	void SAudioToolkitMeterWidget::SetSettings(const FAudioToolkitMeterWidgetSettings& InSettings)
	{
		Settings = InSettings;
		BehaviorSettings = FAudioToolkitValueControlBehaviorSettingsSlate::MakeFrom(InSettings.Behavior, InSettings.Title, FAudioToolkitValueControlInteractionSettings());

		BackgroundFill->SetFillPainterSettings(InSettings.Background);
		BackgroundFill->SetCornerRadius(InSettings.BackgroundCornerRadius);

		Ruler->SetSettings(InSettings.Ruler);
		Ruler->SetOrientation(InSettings.Orientation);
		Ruler->SetUnitsText(BehaviorSettings.UnitsText);

		TitleText->SetText(BehaviorSettings.Title);
		TitleText->SetFont(ValueControlSettingsUtils::ResolveTextFont(BehaviorSettings.TitleFont));
		TitleText->SetColorAndOpacity(BehaviorSettings.TitleColor);
		TitleText->SetVisibility(BehaviorSettings.Title.IsEmpty() ? EVisibility::Collapsed : EVisibility::HitTestInvisible);

		for (int32 ChannelIndex = 0; ChannelIndex < Channels.Num(); ++ChannelIndex)
		{
			ApplySettingsToChannel(Channels[ChannelIndex], ChannelIndex);
		}

		RebuildLayout();

		Mapper.Configure(BehaviorSettings.Mapping, BehaviorSettings.Range, BehaviorSettings.ValueStepSize, BehaviorSettings.CurveExponent);

		HandleMappingChanged();
	}

	void SAudioToolkitMeterWidget::SetChannels(TConstArrayView<FAudioToolkitMeterChannel> InChannels)
	{
		const bool bNumChannelsChanged = InChannels.Num() != Channels.Num();

		StoreChannels(InChannels);

		// Naming a lone channel brings its name row in, so names alone can rebuild too.
		RebuildLayout();

		// New readouts still need the step grid and the width for the range.
		if (bNumChannelsChanged)
		{
			HandleMappingChanged();
		}
		else
		{
			RefreshDisplayedValues();
		}
	}

	int32 SAudioToolkitMeterWidget::GetNumChannels() const
	{
		return Channels.Num();
	}

	FText SAudioToolkitMeterWidget::GetChannelDisplayName(int32 InChannelIndex) const
	{
		if (ChannelNames.IsValidIndex(InChannelIndex) && !ChannelNames[InChannelIndex].IsEmpty())
		{
			return ChannelNames[InChannelIndex];
		}

		return FText::AsNumber(InChannelIndex + 1);
	}

	void SAudioToolkitMeterWidget::SetValues(TConstArrayView<float> InNormalizedValues)
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		CopySanitizedValues(InNormalizedValues, NormalizedValues);

		RefreshDisplayedValues();
	}

	void SAudioToolkitMeterWidget::SetPeakValues(TConstArrayView<float> InNormalizedPeaks)
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		CopySanitizedValues(InNormalizedPeaks, NormalizedPeaks);

		RefreshDisplayedValues();
	}

	void SAudioToolkitMeterWidget::SetValueStarts(TConstArrayView<float> InNormalizedStarts)
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		CopySanitizedValues(InNormalizedStarts, NormalizedValueStarts);

		RefreshDisplayedValues();
	}

	FFloatInterval SAudioToolkitMeterWidget::GetBarFillRange(int32 InChannelIndex) const
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		if (!NormalizedValues.IsValidIndex(InChannelIndex))
		{
			return FFloatInterval(0.0f, 0.0f);
		}

		// A zero start is the travel start; mapped as a level, an inverted decibel range would put it at the far end.
		const float StartLevel = NormalizedValueStarts[InChannelIndex];
		const float StartPosition = StartLevel > 0.0f ? LevelToNormalized(Mapper, StartLevel) : 0.0f;

		// A set start fills only once the level passes it, in travel order, since an inverted decibel range maps the level first.
		const bool bFillsToLevel = StartLevel <= 0.0f || NormalizedValues[InChannelIndex] > StartLevel;
		const float EndPosition = bFillsToLevel ? LevelToNormalized(Mapper, NormalizedValues[InChannelIndex]) : StartPosition;

		return FFloatInterval(FMath::Min(StartPosition, EndPosition), FMath::Max(StartPosition, EndPosition));
	}

	void SAudioToolkitMeterWidget::SetClippingValue(float InNormalizedClipping)
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		NormalizedClipping = SanitizeNormalizedValue(InNormalizedClipping);

		RefreshDisplayedValues();
	}

	void SAudioToolkitMeterWidget::SetCustomMapping(TFunction<float(float)> InMappingFunction)
	{
		Mapper.SetCustomMapping(MoveTemp(InMappingFunction));

		HandleMappingChanged();
	}

	void SAudioToolkitMeterWidget::SetAnimatedFill(bool bInAnimatedFill)
	{
		bAnimatedFill = bInAnimatedFill;

		for (const FChannelWidgets& Channel : Channels)
		{
			Channel.Bar->SetAnimatedFill(bInAnimatedFill);
		}
	}

	void SAudioToolkitMeterWidget::SetBackgroundAnimated(bool bInAnimated)
	{
		BackgroundFill->SetAnimatedFill(bInAnimated);
	}

	void SAudioToolkitMeterWidget::SetChannelBarBrushes(TConstArrayView<FSlateBrush> InBrushes)
	{
		ChannelBarBrushes = InBrushes;

		for (int32 ChannelIndex = 0; ChannelIndex < Channels.Num(); ++ChannelIndex)
		{
			ApplySettingsToChannel(Channels[ChannelIndex], ChannelIndex);
		}
	}

	void SAudioToolkitMeterWidget::SetProceduralFillFactory(const TFunction<TSharedRef<IAudioToolkitProceduralFill>()>& InProceduralFillFactory)
	{
		ProceduralFillFactory = InProceduralFillFactory;

		for (const FChannelWidgets& Channel : Channels)
		{
			Channel.Bar->SetProceduralFill(MakeBarProceduralFill());
		}
	}

	TSharedRef<IAudioDataValueProvider<float>> SAudioToolkitMeterWidget::GetValueProvider() const
	{
		return ValueProvider.ToSharedRef();
	}

	void SAudioToolkitMeterWidget::SetData(const float& InValue)
	{
		SetValues(MakeArrayView(&InValue, 1));
	}

	void SAudioToolkitMeterWidget::SetData(const FAudioToolkitMeterChannelLevels& InData)
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		// The levels are written straight into Slate state, so the providers feeding the meter must deliver on the game thread.
		ensure(IsInGameThread());

		// Stored together and pushed once, since both change on every delivery. Bars past the source channels have no signal.
		CopySanitizedValuesSilencingRest(InData.Levels, NormalizedValues);
		CopySanitizedValuesSilencingRest(InData.Peaks, NormalizedPeaks);

		RefreshDisplayedValues();
	}

	void SAudioToolkitMeterWidget::StoreChannels(TConstArrayView<FAudioToolkitMeterChannel> InChannels)
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		const int32 NumChannels = InChannels.Num();

		ChannelNames.Reset(NumChannels);
		NormalizedValues.Reset(NumChannels);
		NormalizedPeaks.Reset(NumChannels);

		// Bar starts are not part of the channels, so the channels that stay keep theirs.
		NormalizedValueStarts.SetNumZeroed(NumChannels);

		// Stored before the widgets change, since new channel widgets take their name text from ChannelNames.
		for (const FAudioToolkitMeterChannel& Channel : InChannels)
		{
			ChannelNames.Add(Channel.Name);
			NormalizedValues.Add(SanitizeNormalizedValue(Channel.Value));
			NormalizedPeaks.Add(SanitizeNormalizedValue(Channel.PeakValue));
		}

		Channels.SetNum(FMath::Min(Channels.Num(), NumChannels));

		for (int32 ChannelIndex = 0; ChannelIndex < Channels.Num(); ++ChannelIndex)
		{
			Channels[ChannelIndex].Name->SetText(GetChannelDisplayName(ChannelIndex));
		}

		for (int32 ChannelIndex = Channels.Num(); ChannelIndex < NumChannels; ++ChannelIndex)
		{
			Channels.Add(MakeChannelWidgets(ChannelIndex));
		}
	}

	SAudioToolkitMeterWidget::FChannelWidgets SAudioToolkitMeterWidget::MakeChannelWidgets(int32 InChannelIndex)
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		const TSharedRef<SAudioToolkitMeterBarWidget> Bar = SNew(SAudioToolkitMeterBarWidget);
		Bar->SetAnimatedFill(bAnimatedFill);
		Bar->SetProceduralFill(MakeBarProceduralFill());

		const TSharedRef<SAudioToolkitValueTextWidget> ValueLabel = SNew(SAudioToolkitValueTextWidget)
			.OnValueCommitted(this, &SAudioToolkitMeterWidget::HandleTextCommitted, InChannelIndex);

		// The label cannot decide hover-only visibility itself: a Hidden widget is not hit-testable, so it could never
		// become hovered again. This always-visible owner evaluates it instead.
		const TSharedRef<SWidget> ReadoutPanel = SNew(SMeterReadoutPanel)
			.OverflowRoom(this, &SAudioToolkitMeterWidget::GetReadoutOverflowRoom)
			.Visibility(this, &SAudioToolkitMeterWidget::GetLabelVisibility)
			[
				ValueLabel
			];

		const TSharedRef<STextBlock> Name = SNew(STextBlock)
			.Text(GetChannelDisplayName(InChannelIndex));

		FChannelWidgets Channel{
			.Bar          = Bar,
			.ValueLabel   = ValueLabel,
			.ReadoutPanel = ReadoutPanel,
			.Name         = Name };

		ApplySettingsToChannel(Channel, InChannelIndex);

		return Channel;
	}

	void SAudioToolkitMeterWidget::ApplySettingsToChannel(const FChannelWidgets& InChannel, int32 InChannelIndex) const
	{
		const FSlateFontInfo LabelFont = ValueControlSettingsUtils::ResolveTextFont(BehaviorSettings.LabelFont);

		if (ChannelBarBrushes.IsValidIndex(InChannelIndex))
		{
			FAudioToolkitMeterWidgetSettings ChannelSettings = Settings;
			ChannelSettings.Bar.Brush = ChannelBarBrushes[InChannelIndex];

			InChannel.Bar->SetSettings(ChannelSettings);
		}
		else
		{
			InChannel.Bar->SetSettings(Settings);
		}

		// A typed value commits a level, never a peak, so a readout showing the peak takes no input.
		InChannel.ValueLabel->SetUnitsText(BehaviorSettings.UnitsText);
		InChannel.ValueLabel->SetValueTextReadOnly(BehaviorSettings.bLabelReadOnly || Settings.bLabelDisplaysPeak);
		InChannel.ValueLabel->SetBackgroundColor(BehaviorSettings.LabelBackgroundColor);
		InChannel.ValueLabel->SetPadding(BehaviorSettings.LabelPadding);
		InChannel.ValueLabel->SetTextColor(BehaviorSettings.LabelTextColor);
		InChannel.ValueLabel->SetTextFont(LabelFont);

		InChannel.Name->SetFont(LabelFont);
		InChannel.Name->SetColorAndOpacity(BehaviorSettings.LabelTextColor);
	}

	TSharedPtr<IAudioToolkitProceduralFill> SAudioToolkitMeterWidget::MakeBarProceduralFill() const
	{
		return ProceduralFillFactory.IsSet() ? TSharedPtr<IAudioToolkitProceduralFill>(ProceduralFillFactory()) : nullptr;
	}

	void SAudioToolkitMeterWidget::RebuildLayout()
	{
		// Gap between the title and the meter, in slate units.
		constexpr float TitlePadding = 4.0f;

		const FLayoutKey Layout{
			.Orientation    = Settings.Orientation,
			.RulerSide      = Settings.Ruler.Side,
			.LabelPosition  = BehaviorSettings.LabelPosition,
			.TitlePosition  = BehaviorSettings.TitlePosition,
			.NumChannels    = Channels.Num(),
			.bShowNames     = ShouldShowNames(),
			.ChannelSpacing = Settings.ChannelSpacing };

		if (BuiltLayout.IsSet() && BuiltLayout.GetValue() == Layout)
		{
			return;
		}

		BuiltLayout = Layout;

		const TSharedRef<SGridPanel> Grid = SNew(SGridPanel);

		if (Layout.Orientation == Orient_Vertical)
		{
			BuildVerticalGrid(*Grid);
		}
		else
		{
			BuildHorizontalGrid(*Grid);
		}

		// Outside the grid, so the ruler's end labels never paint over it.
		const bool bTitleFirst = Layout.TitlePosition == EAudioToolkitValueControlLabelPosition::Head;
		const TSharedRef<SVerticalBox> Content = SNew(SVerticalBox);

		if (bTitleFirst)
		{
			// Title (above)
			Content->AddSlot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, TitlePadding)
			[
				TitleText.ToSharedRef()
			];
		}

		// Bars, ruler, readouts, and names
		Content->AddSlot()
		.FillHeight(1.0f)
		.Padding(MakeAttributeSP(this, &SAudioToolkitMeterWidget::GetContentPadding))
		[
			Grid
		];

		if (!bTitleFirst)
		{
			// Title (below)
			Content->AddSlot()
			.AutoHeight()
			.Padding(0.0f, TitlePadding, 0.0f, 0.0f)
			[
				TitleText.ToSharedRef()
			];
		}

		ChildSlot
		[
			SNew(SOverlay)

			// Background, behind everything else
			+ SOverlay::Slot()
			[
				BackgroundFill.ToSharedRef()
			]

			// Title and meter
			+ SOverlay::Slot()
			.Padding(TAttribute<FMargin>::CreateSPLambda(this, [this]()
			{
				return Settings.BackgroundPadding;
			}))
			[
				Content
			]
		];
	}

	void SAudioToolkitMeterWidget::BuildVerticalGrid(SGridPanel& InGrid) const
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		// Gap between the readouts (or the bars) and the names below them, in slate units.
		constexpr float NamePadding = 2.0f;

		// Rows: readouts (Head), bars, readouts (Tail), names. Empty rows take no room. The ruler takes the cell beside the
		// bars, so it shares their travel length and needs no insets; each readout takes its bar's column, so it centers on
		// its bar alone rather than on bar plus ruler. The channel spacing takes its own column between neighboring bars,
		// since the fill columns split the width equally and padding inside a bar's column would narrow that bar alone.
		constexpr int32 BarRow = 1;
		constexpr int32 NameRow = 3;

		const int32 NumChannels = Channels.Num();
		const bool bRulerFirst = BuiltLayout->RulerSide == EAudioToolkitRulerSide::LeftOrTop;
		const int32 RulerColumn = bRulerFirst ? 0 : FMath::Max(2 * NumChannels - 1, 0);
		const int32 FirstChannelColumn = bRulerFirst ? 1 : 0;
		const bool bLabelFirst = BuiltLayout->LabelPosition == EAudioToolkitValueControlLabelPosition::Head;
		const int32 LabelRow = bLabelFirst ? 0 : 2;
		const FMargin LabelGap = bLabelFirst ? FMargin(0.0f, 0.0f, 0.0f, LabelPadding) : FMargin(0.0f, LabelPadding, 0.0f, 0.0f);

		InGrid.SetRowFill(BarRow, 1.0f);

		// Ruler (left or right of the bars)
		InGrid.AddSlot(RulerColumn, BarRow)
		[
			Ruler.ToSharedRef()
		];

		for (int32 ChannelIndex = 0; ChannelIndex < NumChannels; ++ChannelIndex)
		{
			const FChannelWidgets& Channel = Channels[ChannelIndex];
			const int32 Column = FirstChannelColumn + 2 * ChannelIndex;

			InGrid.SetColumnFill(Column, 1.0f);

			if (ChannelIndex > 0)
			{
				// Channel spacing (left of the bar)
				InGrid.AddSlot(Column - 1, BarRow)
				[
					SNew(SSpacer)
					.Size(FVector2D(BuiltLayout->ChannelSpacing, 0.0f))
				];
			}

			// Bar, kept at its desired width when a readout or name widens the column
			InGrid.AddSlot(Column, BarRow)
			.HAlign(HAlign_Center)
			[
				Channel.Bar.ToSharedRef()
			];

			// Readout (above or below the bar)
			InGrid.AddSlot(Column, LabelRow)
			.Padding(LabelGap)
			[
				Channel.ReadoutPanel.ToSharedRef()
			];

			if (BuiltLayout->bShowNames)
			{
				// Name (below the bar and its readout)
				InGrid.AddSlot(Column, NameRow)
				.Padding(0.0f, NamePadding, 0.0f, 0.0f)
				.HAlign(HAlign_Center)
				[
					Channel.Name.ToSharedRef()
				];
			}
		}
	}

	void SAudioToolkitMeterWidget::BuildHorizontalGrid(SGridPanel& InGrid) const
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		// Gap between a name and its readout (or bar), in slate units.
		constexpr float NamePadding = 6.0f;

		// Columns: names, readouts (Head), bars, readouts (Tail). Empty columns take no room. The ruler takes the cell
		// beside the bars, so it shares their travel length and needs no insets. The channel spacing takes its own row
		// between neighboring bars, so every bar gets the same height.
		constexpr int32 NameColumn = 0;
		constexpr int32 BarColumn = 2;

		const int32 NumChannels = Channels.Num();
		const bool bRulerFirst = BuiltLayout->RulerSide == EAudioToolkitRulerSide::LeftOrTop;
		const int32 RulerRow = bRulerFirst ? 0 : FMath::Max(2 * NumChannels - 1, 0);
		const int32 FirstChannelRow = bRulerFirst ? 1 : 0;
		const bool bLabelFirst = BuiltLayout->LabelPosition == EAudioToolkitValueControlLabelPosition::Head;
		const int32 LabelColumn = bLabelFirst ? 1 : 3;
		const FMargin LabelGap = bLabelFirst ? FMargin(0.0f, 0.0f, LabelPadding, 0.0f) : FMargin(LabelPadding, 0.0f, 0.0f, 0.0f);

		InGrid.SetColumnFill(BarColumn, 1.0f);

		// Ruler (above or below the bars)
		InGrid.AddSlot(BarColumn, RulerRow)
		[
			Ruler.ToSharedRef()
		];

		for (int32 ChannelIndex = 0; ChannelIndex < NumChannels; ++ChannelIndex)
		{
			const FChannelWidgets& Channel = Channels[ChannelIndex];
			const int32 Row = FirstChannelRow + 2 * ChannelIndex;

			InGrid.SetRowFill(Row, 1.0f);

			if (ChannelIndex > 0)
			{
				// Channel spacing (above the bar)
				InGrid.AddSlot(BarColumn, Row - 1)
				[
					SNew(SSpacer)
					.Size(FVector2D(0.0f, BuiltLayout->ChannelSpacing))
				];
			}

			// Bar
			InGrid.AddSlot(BarColumn, Row)
			.VAlign(VAlign_Center)
			[
				Channel.Bar.ToSharedRef()
			];

			// Readout (left or right of the bar)
			InGrid.AddSlot(LabelColumn, Row)
			.Padding(LabelGap)
			[
				Channel.ReadoutPanel.ToSharedRef()
			];

			if (BuiltLayout->bShowNames)
			{
				// Name (left of the bar and its readout)
				InGrid.AddSlot(NameColumn, Row)
				.Padding(0.0f, 0.0f, NamePadding, 0.0f)
				.VAlign(VAlign_Center)
				[
					Channel.Name.ToSharedRef()
				];
			}
		}
	}

	void SAudioToolkitMeterWidget::HandleMappingChanged()
	{
		const FAudioToolkitValueRange EffectiveRange = Mapper.GetEffectiveRange();

		Ruler->SetMapper(Mapper);

		for (const FChannelWidgets& Channel : Channels)
		{
			Channel.ValueLabel->SetStepSize(BehaviorSettings.ValueStepSize, EffectiveRange.Start);
			Channel.ValueLabel->UpdateWidthForRange(EffectiveRange);
		}

		RefreshDisplayedValues();
	}

	void SAudioToolkitMeterWidget::RefreshDisplayedValues()
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		// The bars and their lines follow the levels continuously; only the readouts round to the step grid, like the value
		// controls' readouts, since a meter is not an input and a snapped bar would move in jumps.
		const float ClippingPosition = LevelToNormalized(Mapper, NormalizedClipping);

		// The first publish, or a different number of bars, always reaches the listeners.
		const bool bFirstPublish = PublishedBarPositions.IsEmpty() && !Channels.IsEmpty();
		const bool bNumBarsChanged = PublishedBarPositions.Num() != Channels.Num();
		bool bBarPositionsChanged = bNumBarsChanged;
		bool bFirstBarPositionChanged = bFirstPublish;

		PublishedBarPositions.SetNumZeroed(Channels.Num());

		for (int32 ChannelIndex = 0; ChannelIndex < Channels.Num(); ++ChannelIndex)
		{
			const FChannelWidgets& Channel = Channels[ChannelIndex];
			const FFloatInterval FillRange = GetBarFillRange(ChannelIndex);
			const float BarPosition = LevelToNormalized(Mapper, NormalizedValues[ChannelIndex]);
			const float PeakPosition = LevelToNormalized(Mapper, NormalizedPeaks[ChannelIndex]);

			Channel.Bar->SetValueStart(FillRange.Min);
			Channel.Bar->SetValue(FillRange.Max);
			Channel.Bar->SetPeakValue(PeakPosition);
			Channel.Bar->SetClippingValue(ClippingPosition);
			Channel.ValueLabel->SetValue(Mapper.ToValue(Settings.bLabelDisplaysPeak ? PeakPosition : BarPosition));

			if (!FMath::IsNearlyEqual(PublishedBarPositions[ChannelIndex], BarPosition))
			{
				PublishedBarPositions[ChannelIndex] = BarPosition;
				bBarPositionsChanged = true;
				bFirstBarPositionChanged |= ChannelIndex == 0;
			}
		}

		if (bFirstBarPositionChanged)
		{
			ValueProvider->Publish(PublishedBarPositions[0]);
		}
		else if (bNumBarsChanged && Channels.IsEmpty())
		{
			// Without bars there is no first position, so listeners read the travel start.
			ValueProvider->Publish(0.0f);
		}

		if (bBarPositionsChanged)
		{
			OnBarPositionsChanged.ExecuteIfBound(PublishedBarPositions);
		}
	}

	void SAudioToolkitMeterWidget::HandleTextCommitted(float InTypedValue, int32 InChannelIndex)
	{
		using namespace SAudioToolkitMeterWidgetPrivate;

		if (!NormalizedValues.IsValidIndex(InChannelIndex))
		{
			return;
		}

		// Held locally: a receiver of the value published below may change the channels before the commit is reported.
		const float CommittedValue = SanitizeNormalizedValue(ValueToLevel(Mapper, InTypedValue));
		NormalizedValues[InChannelIndex] = CommittedValue;

		RefreshDisplayedValues();

		OnValueCommitted.ExecuteIfBound(InChannelIndex, CommittedValue);
	}

	bool SAudioToolkitMeterWidget::ShouldShowNames() const
	{
		const bool bLoneUnnamedChannel = Channels.Num() == 1 && (!ChannelNames.IsValidIndex(0) || ChannelNames[0].IsEmpty());

		return Settings.bShowChannelNames && !Channels.IsEmpty() && !bLoneUnnamedChannel;
	}

	EVisibility SAudioToolkitMeterWidget::GetLabelVisibility() const
	{
		if (!BehaviorSettings.ShowLabel.Get(true))
		{
			return EVisibility::Collapsed;
		}
		else if (BehaviorSettings.ShowLabelOnlyOnHover.Get(false) && !IsHovered())
		{
			// Hidden, not collapsed, so the layout stays stable while hovering toggles.
			return EVisibility::Hidden;
		}

		return EVisibility::Visible;
	}

	FMargin SAudioToolkitMeterWidget::GetContentPadding() const
	{
		const FLayoutKey Layout = BuiltLayout.Get(FLayoutKey());
		const bool bVertical = Layout.Orientation == Orient_Vertical;

		// The readouts' row (or column) already leaves room beside the bar end it sits at, unless they are collapsed; so do
		// the names, below a vertical meter's bars and left of a horizontal one's.
		const float Overhang = Ruler->GetLabelOverhang();
		const bool bLabelTakesRoom = GetLabelVisibility() != EVisibility::Collapsed;
		const bool bLabelAtHead = Layout.LabelPosition == EAudioToolkitValueControlLabelPosition::Head;
		const bool bHeadTaken = (bLabelTakesRoom && bLabelAtHead) || (Layout.bShowNames && !bVertical);
		const bool bTailTaken = (bLabelTakesRoom && !bLabelAtHead) || (Layout.bShowNames && bVertical);
		const float HeadPadding = bHeadTaken ? 0.0f : Overhang;
		const float TailPadding = bTailTaken ? 0.0f : Overhang;

		// Head is the top of a vertical meter and the left of a horizontal one.
		return bVertical ? FMargin(0.0f, HeadPadding, 0.0f, TailPadding) : FMargin(HeadPadding, 0.0f, TailPadding, 0.0f);
	}

	FMargin SAudioToolkitMeterWidget::GetReadoutOverflowRoom() const
	{
		if (Channels.Num() != 1)
		{
			return FMargin(0.0f);
		}

		// The ruler's cell is the only room beside the bar; the opposite cell is empty and zero-sized.
		const FLayoutKey Layout = BuiltLayout.Get(FLayoutKey());
		const bool bVertical = Layout.Orientation == Orient_Vertical;
		const FVector2f RulerSize = Ruler->GetDesiredSize();
		const float RulerCrossSize = static_cast<float>(bVertical ? RulerSize.X : RulerSize.Y);
		const bool bRulerLeading = Layout.RulerSide == EAudioToolkitRulerSide::LeftOrTop;
		const float LeadingRoom = bRulerLeading ? RulerCrossSize : 0.0f;
		const float TrailingRoom = bRulerLeading ? 0.0f : RulerCrossSize;

		return bVertical ? FMargin(LeadingRoom, 0.0f, TrailingRoom, 0.0f) : FMargin(0.0f, LeadingRoom, 0.0f, TrailingRoom);
	}
}
