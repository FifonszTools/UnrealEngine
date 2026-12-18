// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SAudioToolkitLoudnessMeterPanelWidget.h"

#include "Brushes/SlateColorBrush.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "CoreGlobals.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Timespan.h"
#include "Settings/AudioToolkitValueControlSettings.h"
#include "Styling/CoreStyle.h"
#include "Styling/StyleColors.h"
#include "Styling/StyleDefaults.h"
#include "Templates/Function.h"
#include "Utils/AudioToolkitCoreStyle.h"
#include "Utils/AudioToolkitMenuEntryHelpers.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/SAudioToolkitDragReorderableTileView.h"
#include "Widgets/SAudioToolkitFillWidget.h"
#include "Widgets/SAudioToolkitMeterWidget.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "AudioToolkitLoudnessMeterPanelWidget"

namespace UE::Audio::WidgetToolkit
{
	namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate
	{
		using ERow = LoudnessMeterUtils::ERow;

		constexpr float ValueTileWidth = 68.0f;
		constexpr float ValueTileHeight = 75.0f;
		constexpr float MeterTileWidth = 79.0f;
		constexpr float MeterTileMinHeight = 160.0f;

		// Room above the header and below the meters row; a meter tile pads its own content by MeterTilePadding.
		constexpr float PanelEdgePadding = 10.0f;
		constexpr float MeterTilePadding = 3.0f;

		// Room on each side of the separators and the reference levels; the settings button keeps it from the right edge.
		constexpr float ContentSidePadding = 8.0f;

		int32 ToIndex(EAudioToolkitLoudnessMetric InMetric)
		{
			return static_cast<int32>(InMetric);
		}

		// A bar position (0..1) for a level in displayed units, on the metric's scale.
		float ToTravel(float InDisplayedLevel, const FFloatInterval& InScaleRange)
		{
			return FMath::Clamp((InDisplayedLevel - InScaleRange.Min) / FMath::Max(InScaleRange.Size(), UE_KINDA_SMALL_NUMBER), 0.0f, 1.0f);
		}

		bool IsEmptyResult(const FAudioToolkitLoudnessValues& InValues)
		{
			return InValues.AnalysisTimeSeconds == 0.0f
				&& !InValues.MomentaryLoudness.IsSet()
				&& !InValues.ShortTermLoudness.IsSet()
				&& !InValues.IntegratedLoudness.IsSet()
				&& !InValues.LoudnessRange.IsSet()
				&& !InValues.TruePeakDb.IsSet();
		}

		bool IsHoldMax(const FAudioToolkitLoudnessMetricDisplaySettings& InDisplaySettings, ERow InRow)
		{
			return InRow == ERow::Values ? InDisplaySettings.bHoldMaxForValue : InDisplaySettings.bHoldMaxForMeter;
		}

		bool& GetHoldMax(FAudioToolkitLoudnessMetricDisplaySettings& InDisplaySettings, ERow InRow)
		{
			return InRow == ERow::Values ? InDisplaySettings.bHoldMaxForValue : InDisplaySettings.bHoldMaxForMeter;
		}

		bool& GetShowInRow(FAudioToolkitLoudnessMetricDisplaySettings& InDisplaySettings, ERow InRow)
		{
			return InRow == ERow::Values ? InDisplaySettings.bShowValue : InDisplaySettings.bShowMeter;
		}

		const FTableRowStyle& GetTileRowStyle()
		{
			static const FTableRowStyle TileRowStyle = []()
			{
				const FSlateRoundedBoxBrush RoundedPanelBrush(FStyleColors::Panel, 4.0f);

				FTableRowStyle Style = FCoreStyle::Get().GetWidgetStyle<FTableRowStyle>("TableView.Row");
				Style.SetEvenRowBackgroundHoveredBrush(RoundedPanelBrush);
				Style.SetOddRowBackgroundHoveredBrush(RoundedPanelBrush);
				Style.SetSelectorFocusedBrush(FSlateNoResource());

				return Style;
			}();

			return TileRowStyle;
		}

		TSharedRef<SWidget> MakeSeparator(const TAttribute<EVisibility>& InVisibility = EVisibility::Visible)
		{
			return SNew(SSeparator)
				.Visibility(InVisibility)
				.SeparatorImage(FCoreStyle::Get().GetBrush("WhiteBrush"))
				.Orientation(Orient_Horizontal)
				.Thickness(1.0f)
				.ColorAndOpacity(FLinearColor::White.CopyWithNewOpacity(0.25f));
		}

		// A reference level's bold label and its value.
		TSharedRef<SWidget> MakeReferenceRow(const FText& InLabel, const TAttribute<FText>& InValue)
		{
			return SNew(SHorizontalBox)

				// Label
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 10))
					.Text(InLabel)
				]

				// Value
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(STextBlock)
					.Font(FStyleDefaults::GetFontInfo(10))
					.Text(InValue)
				];
		}
	}

	// One metric as a tile view item; the tile views tell items apart by pointer.
	struct FAudioToolkitLoudnessMetricTileItem
	{
		EAudioToolkitLoudnessMetric Metric = EAudioToolkitLoudnessMetric::Integrated;
	};

	/**
	 * A metric's tile dragged from one of the panel's tile views. Its decorator shows the tile's content.
	 */
	class FAudioToolkitLoudnessMetricDragDropOperation : public TAudioToolkitTileDragDropOperation<TSharedRef<FAudioToolkitLoudnessMetricTileItem>, FAudioToolkitLoudnessMetricDragDropOperation>
	{
	public:
		using Base = TAudioToolkitTileDragDropOperation<TSharedRef<FAudioToolkitLoudnessMetricTileItem>, FAudioToolkitLoudnessMetricDragDropOperation>;

		DRAG_DROP_OPERATOR_TYPE(FAudioToolkitLoudnessMetricDragDropOperation, Base)

		FAudioToolkitLoudnessMetricDragDropOperation(const TSharedRef<STileViewType>& InSourceTileView, const TSharedRef<FAudioToolkitLoudnessMetricTileItem>& InItem, const TSharedRef<SWidget>& InDecoratorContent)
			: Base(InSourceTileView)
			, Item(InItem)
			, DecoratorContent(InDecoratorContent)
		{
			Construct();
		}

		// TAudioToolkitTileDragDropOperation interface overrides
		virtual const TSharedRef<FAudioToolkitLoudnessMetricTileItem>& GetItem() const override
		{
			return Item;
		}

		// FDragDropOperation interface overrides
		virtual TSharedPtr<SWidget> GetDefaultDecorator() const override
		{
			static const FSlateColorBrush BackgroundBrush(FStyleColors::Panel);
			static const FSlateRoundedBoxBrush BorderBrush(FStyleColors::Select, 4.0f);
			static const FSlateRoundedBoxBrush InteriorBrush(FStyleColors::Panel, 4.0f);

			return SNew(SBox)
				.MaxDesiredHeight(180.0f)
				.MinDesiredWidth(66.0f)
				[
					// Background
					SNew(SBorder)
					.BorderImage(&BackgroundBrush)
					.Padding(0.0f)
					[
						// Selection highlight
						SNew(SBorder)
						.BorderImage(&BorderBrush)
						.Padding(1.0f)
						[
							// Tile content
							SNew(SBorder)
							.BorderImage(&InteriorBrush)
							[
								DecoratorContent
							]
						]
					]
				];
		}

	private:
		const TSharedRef<FAudioToolkitLoudnessMetricTileItem> Item;
		const TSharedRef<SWidget> DecoratorContent;
	};

	/**
	 * One of the panel's two rows of tiles. Dragging a tile starts an operation for the selected tile; its content comes
	 * from the panel.
	 */
	class SAudioToolkitLoudnessMetricTileView : public SAudioToolkitDragReorderableTileView<FAudioToolkitLoudnessMetricDragDropOperation>
	{
	public:
		using Base = SAudioToolkitDragReorderableTileView<FAudioToolkitLoudnessMetricDragDropOperation>;

		DECLARE_DELEGATE_RetVal_OneParam(TSharedRef<SWidget>, FOnMakeTileContent, EAudioToolkitLoudnessMetric /*InMetric*/);

		void Construct(const Base::Base::FArguments& InArgs, const FOnSetShowItem& InOnSetShowItem, const FOnReorderItems& InOnReorderItems, const FSimpleDelegate& InOnDropFinished, const FOnMakeTileContent& InOnMakeTileContent)
		{
			Base::Construct(InArgs, InOnSetShowItem, InOnReorderItems, InOnDropFinished);

			OnMakeTileContent = InOnMakeTileContent;
		}

		TSharedRef<SWidget> MakeTileContent(EAudioToolkitLoudnessMetric InMetric) const
		{
			return OnMakeTileContent.IsBound() ? OnMakeTileContent.Execute(InMetric) : SNullWidget::NullWidget;
		}

		bool HasDragDropOperation() const
		{
			return WeakDragDropOperation.IsValid();
		}

		// A row's tile: the content, under a darkening overlay while dragged. Meter tiles also sit on a recessed panel and
		// get a hover outline.
		static TSharedRef<ITableRow> MakeTileRow(const TSharedRef<FAudioToolkitLoudnessMetricTileItem>& InItem, const TSharedRef<STableViewBase>& InOwnerTable, LoudnessMeterUtils::ERow InRow);

		// SAudioToolkitDragReorderableTileView interface overrides
		virtual TSharedPtr<FAudioToolkitLoudnessMetricDragDropOperation> CreateDragDropOperation() override
		{
			// Single selection, so the selected item is the dragged one.
			const TArray<TSharedRef<FAudioToolkitLoudnessMetricTileItem>> SelectedTileItems = GetSelectedItems();
			if (SelectedTileItems.IsEmpty())
			{
				return nullptr;
			}

			const TSharedRef<FAudioToolkitLoudnessMetricTileItem>& DraggedItem = SelectedTileItems[0];
			const TSharedRef<FAudioToolkitLoudnessMetricDragDropOperation> DragDropOperation = MakeShared<FAudioToolkitLoudnessMetricDragDropOperation>(SharedThis(this), DraggedItem, MakeTileContent(DraggedItem->Metric));

			WeakDragDropOperation = DragDropOperation;

			return DragDropOperation;
		}

	private:
		FOnMakeTileContent OnMakeTileContent;
		TWeakPtr<FDragDropOperation> WeakDragDropOperation;
	};

	/**
	 * A metric's tile, darkened while it is being dragged and outlined while hovered.
	 */
	class SAudioToolkitLoudnessMetricTile : public SAudioToolkitDragReorderableTile<FAudioToolkitLoudnessMetricDragDropOperation>
	{
	public:
		const FSlateBrush* GetHoveredBorder() const
		{
			static const FSlateRoundedBoxBrush HoveredBrush(FStyleColors::Hover, 4.0f);

			return IsHovered() ? &HoveredBrush : nullptr;
		}

		FLinearColor GetDraggedOverlayColor() const
		{
			return IsBeingDragged() ? FStyleColors::Recessed.GetSpecifiedColor().CopyWithNewOpacity(0.9f) : FLinearColor::Transparent;
		}
	};

	TSharedRef<ITableRow> SAudioToolkitLoudnessMetricTileView::MakeTileRow(const TSharedRef<FAudioToolkitLoudnessMetricTileItem>& InItem, const TSharedRef<STableViewBase>& InOwnerTable, LoudnessMeterUtils::ERow InRow)
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		static const FSlateRoundedBoxBrush RoundedPanelBrush(FStyleColors::Panel, 4.0f);

		const TSharedRef<SAudioToolkitLoudnessMetricTileView> OwnerTileView = StaticCastSharedRef<SAudioToolkitLoudnessMetricTileView>(InOwnerTable);

		const TSharedRef<SAudioToolkitLoudnessMetricTile> Tile = SNew(SAudioToolkitLoudnessMetricTile, InOwnerTable)
			.ShowSelection(false)
			.Style(&GetTileRowStyle());

		const TSharedRef<SWidget> TileContent = OwnerTileView->MakeTileContent(InItem->Metric);

		if (InRow == ERow::Values)
		{
			Tile->SetContent(
				SNew(SOverlay)

				// Tile content
				+ SOverlay::Slot()
				[
					TileContent
				]

				// Dragged overlay
				+ SOverlay::Slot()
				[
					SNew(SColorBlock)
					.Visibility(EVisibility::HitTestInvisible)
					.Color(Tile, &SAudioToolkitLoudnessMetricTile::GetDraggedOverlayColor)
				]);

			return Tile;
		}

		Tile->SetContent(
			SNew(SOverlay)

			// Recessed background
			+ SOverlay::Slot()
			[
				SNew(SColorBlock)
				.Color(FStyleColors::Recessed.GetSpecifiedColor())
			]

			// Tile content with hover outline, its bar taking the row's height
			+ SOverlay::Slot()
			[
				SNew(SBox)
				.VAlign(VAlign_Fill)
				.Padding(MeterTilePadding)
				[
					SNew(SBorder)
					.BorderImage(Tile, &SAudioToolkitLoudnessMetricTile::GetHoveredBorder)
					.Padding(1.0f)
					[
						SNew(SBorder)
						.BorderImage(&RoundedPanelBrush)
						.Padding(0.0f, 8.0f)
						[
							TileContent
						]
					]
				]
			]

			// Dragged overlay
			+ SOverlay::Slot()
			[
				SNew(SColorBlock)
				.Visibility(EVisibility::HitTestInvisible)
				.Color(Tile, &SAudioToolkitLoudnessMetricTile::GetDraggedOverlayColor)
			]);

		return Tile;
	}

	void SAudioToolkitLoudnessMeterPanelWidget::Construct(const FArguments& InArgs)
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		Settings = InArgs._Settings;
		OnResetAnalysis = InArgs._OnResetAnalysis;
		OnSettingsChanged = InArgs._OnSettingsChanged;

		MetricItems.Reserve(LoudnessMeterUtils::NumMetrics);

		for (int32 MetricIndex = 0; MetricIndex < LoudnessMeterUtils::NumMetrics; ++MetricIndex)
		{
			MetricItems.Add(MakeShared<FAudioToolkitLoudnessMetricTileItem>(FAudioToolkitLoudnessMetricTileItem{ .Metric = static_cast<EAudioToolkitLoudnessMetric>(MetricIndex) }));
		}

		RefreshTileItems();

		ValuesTileView = MakeTileView(ERow::Values);
		MetersTileView = MakeTileView(ERow::Meters);

		// Tiles move between the two rows, and never to another panel's rows.
		SAudioToolkitLoudnessMetricTileView::LinkTileViews(ValuesTileView.ToSharedRef(), MetersTileView.ToSharedRef());

		ChildSlot
		[
			SNew(SOverlay)

			// Background
			+ SOverlay::Slot()
			[
				SAssignNew(BackgroundFill, SAudioToolkitFillWidget)
				.Visibility(EVisibility::HitTestInvisible)
			]

			// Content
			+ SOverlay::Slot()
			[
				SNew(SVerticalBox)
				.Clipping(EWidgetClipping::ClipToBounds)

				// Header
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					MakeHeader()
				]

				// Separator
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(ContentSidePadding, 2.0f)
				[
					MakeSeparator()
				]

				// Reference levels
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(ContentSidePadding, 2.0f)
				[
					MakeReferenceLevels()
				]

				// Separator
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(ContentSidePadding, 2.0f)
				[
					MakeSeparator()
				]

				// Values row
				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					ValuesTileView.ToSharedRef()
				]

				// Separator under the values row
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(ContentSidePadding, 2.0f)
				[
					MakeSeparator(MakeAttributeSP(this, &SAudioToolkitLoudnessMeterPanelWidget::GetValuesRowVisibility))
				]

				// Meters row
				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				.Padding(0.0f, 0.0f, 0.0f, PanelEdgePadding - MeterTilePadding)
				[
					MetersTileView.ToSharedRef()
				]
			]
		];

		BackgroundFill->SetSettings(Settings.BackgroundSettings);
	}

	void SAudioToolkitLoudnessMeterPanelWidget::SetSettings(const FAudioToolkitLoudnessMeterPanelWidgetSettings& InSettings)
	{
		Settings = InSettings;

		if (BackgroundFill.IsValid())
		{
			BackgroundFill->SetSettings(Settings.BackgroundSettings);
		}

		RefreshTileItems();
		RefreshMeters(EMeterRestyle::Always);
	}

	const FAudioToolkitLoudnessMeterPanelWidgetSettings& SAudioToolkitLoudnessMeterPanelWidget::GetSettings() const
	{
		return Settings;
	}

	TOptional<float> SAudioToolkitLoudnessMeterPanelWidget::GetDisplayedLevel(EAudioToolkitLoudnessMetric InMetric, LoudnessMeterUtils::ERow InRow) const
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		if (IsHoldMax(LoudnessMeterUtils::GetDisplaySettings(Settings, InMetric), InRow) && LoudnessMeterUtils::SupportsHoldMax(InMetric))
		{
			return MaxLevels[ToIndex(InMetric)];
		}

		return LoudnessMeterUtils::GetLevel(LatestValues, InMetric);
	}

	void SAudioToolkitLoudnessMeterPanelWidget::ResetMaxLevel(EAudioToolkitLoudnessMetric InMetric)
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		MaxLevels[ToIndex(InMetric)].Reset();

		RefreshMeters(EMeterRestyle::IfStyleKeyChanged);
	}

	void SAudioToolkitLoudnessMeterPanelWidget::SetBackgroundAnimated(bool bInAnimated)
	{
		if (BackgroundFill.IsValid())
		{
			BackgroundFill->SetAnimatedFill(bInAnimated);
		}
	}

	void SAudioToolkitLoudnessMeterPanelWidget::SetData(const FAudioToolkitLoudnessValues& InData)
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		// The values are written straight into Slate state, so the providers feeding the panel must deliver on the game thread.
		ensureMsgf(IsInGameThread(), TEXT("SAudioToolkitLoudnessMeterPanelWidget::SetData was called off the game thread. Deliver the data on the game thread (a core ticker or AsyncTask), or feed audio from another thread through an IAudioSampleSource in an FAudioToolkitSamplesDataProvider."));

		// The analysis time goes back when the provider starts over, as on a new sample rate or channel count.
		const bool bAnalysisRestarted = InData.AnalysisTimeSeconds < LatestValues.AnalysisTimeSeconds;

		LatestValues = InData;

		if (IsEmptyResult(InData) || bAnalysisRestarted)
		{
			for (TOptional<float>& MaxLevel : MaxLevels)
			{
				MaxLevel.Reset();
			}
		}

		// An empty result sets no level, so it holds nothing.
		for (int32 MetricIndex = 0; MetricIndex < LoudnessMeterUtils::NumMetrics; ++MetricIndex)
		{
			const EAudioToolkitLoudnessMetric Metric = static_cast<EAudioToolkitLoudnessMetric>(MetricIndex);
			const TOptional<float> Level = LoudnessMeterUtils::GetLevel(InData, Metric);

			if (LoudnessMeterUtils::SupportsHoldMax(Metric) && Level.IsSet())
			{
				TOptional<float>& MaxLevel = MaxLevels[MetricIndex];
				MaxLevel = MaxLevel.IsSet() ? FMath::Max(MaxLevel.GetValue(), Level.GetValue()) : Level.GetValue();
			}
		}

		RefreshMeters(EMeterRestyle::IfStyleKeyChanged);
	}

	FReply SAudioToolkitLoudnessMeterPanelWidget::OnMouseButtonUp(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent)
	{
		if (InMouseEvent.GetEffectingButton() != EKeys::RightMouseButton || Settings.OptionsMenu != EAudioToolkitLoudnessMeterOptionsMenu::ContextMenu)
		{
			return FReply::Unhandled();
		}

		MenuEntryHelpers::PushContextMenu(AsShared(), InMouseEvent, BuildOptionsMenu());

		return FReply::Handled();
	}

	TSharedRef<SWidget> SAudioToolkitLoudnessMeterPanelWidget::MakeHeader()
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		return SNew(SBox)
			.Padding(0.0f, PanelEdgePadding)
			[
				SNew(SOverlay)

				// Analysis timer and reset button
				+ SOverlay::Slot()
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				[
					SNew(SHorizontalBox)
					.Visibility(this, &SAudioToolkitLoudnessMeterPanelWidget::GetTimerVisibility)

					// Timer
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(SBorder)
						.Padding(8.0f, 4.0f)
						[
							SNew(STextBlock)
							.Font(FStyleDefaults::GetFontInfo(10))
							.Text(this, &SAudioToolkitLoudnessMeterPanelWidget::GetAnalysisTimeText)
							.ToolTipText(LOCTEXT("AnalysisTimerToolTip", "Elapsed analysis time for integrated (long-term) loudness.\nIntegrated loudness averages over the entire measurement window.\nReset to start a new measurement."))
						]
					]

					// Reset button
					+ SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(SButton)
						.ButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
						.Visibility(OnResetAnalysis.IsBound() ? EVisibility::Visible : EVisibility::Hidden)
						.OnClicked_Lambda([this]()
						{
							OnResetAnalysis.ExecuteIfBound();

							return FReply::Handled();
						})
						.ToolTipText(LOCTEXT("ResetButtonToolTip", "Reset loudness analyzers"))
						[
							SNew(SImage)
							.Image(CoreStyle::GetBrush(CoreStyle::ResetToDefaultBrushName))
							.ColorAndOpacity(FSlateColor::UseForeground())
						]
					]
				]

				// Settings button
				+ SOverlay::Slot()
				.HAlign(HAlign_Right)
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, ContentSidePadding, 0.0f)
				[
					SNew(SComboButton)
					.Visibility(this, &SAudioToolkitLoudnessMeterPanelWidget::GetSettingsButtonVisibility)
					.ComboButtonStyle(&FCoreStyle::Get().GetWidgetStyle<FComboButtonStyle>("SimpleComboButton"))
					.OnGetMenuContent(this, &SAudioToolkitLoudnessMeterPanelWidget::BuildOptionsMenu)
					.HasDownArrow(false)
					.MenuPlacement(MenuPlacement_ComboBoxRight)
					.ToolTipText(LOCTEXT("OptionsButtonToolTip", "Options"))
					.ButtonContent()
					[
						SNew(SBox)
						.Padding(5.0f, 0.0f)
						[
							SNew(SImage)
							.Image(FCoreStyle::Get().GetBrush("Icons.Settings"))
							.ColorAndOpacity(FSlateColor::UseForeground())
							.DesiredSizeOverride(FVector2D(20.0f, 20.0f))
						]
					]
				]
			];
	}

	TSharedRef<SWidget> SAudioToolkitLoudnessMeterPanelWidget::MakeReferenceLevels()
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		return SNew(SVerticalBox)

			// Target loudness
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 6.0f)
			.HAlign(HAlign_Center)
			[
				MakeReferenceRow(LOCTEXT("TargetLoudnessLabel", "  Target Loudness: "), TAttribute<FText>::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::GetTargetText))
			]

			// True peak limit
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			[
				MakeReferenceRow(LOCTEXT("TruePeakLimitLabel", "True Peak Limit: "), TAttribute<FText>::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::GetTruePeakLimitText))
			];
	}

	TSharedRef<SAudioToolkitLoudnessMetricTileView> SAudioToolkitLoudnessMeterPanelWidget::MakeTileView(LoudnessMeterUtils::ERow InRow)
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		const bool bValuesRow = InRow == ERow::Values;

		const TSharedRef<SAudioToolkitLoudnessMetricTileView> TileView = SNew(SAudioToolkitLoudnessMetricTileView,
				SAudioToolkitLoudnessMetricTileView::FOnSetShowItem::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::HandleSetShowItem, InRow),
				SAudioToolkitLoudnessMetricTileView::FOnReorderItems::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::HandleReorderItems, InRow),
				FSimpleDelegate::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::NotifySettingsChanged),
				SAudioToolkitLoudnessMetricTileView::FOnMakeTileContent::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::MakeTileContent, InRow))
			.ListItemsSource(bValuesRow ? &ValueTileItems : &MeterTileItems)
			.OnGenerateTile_Lambda([InRow](TSharedRef<FAudioToolkitLoudnessMetricTileItem> InItem, const TSharedRef<STableViewBase>& InOwnerTable)
			{
				return SAudioToolkitLoudnessMetricTileView::MakeTileRow(InItem, InOwnerTable, InRow);
			})
			.ItemWidth(bValuesRow ? ValueTileWidth : MeterTileWidth)
			.ItemHeight(ValueTileHeight)
			.ItemAlignment(EListItemAlignment::CenterAligned)
			.SelectionMode(ESelectionMode::Single)
			.ScrollbarVisibility(bValuesRow ? EVisibility::Visible : EVisibility::Collapsed)
			.OnMouseButtonClick(this, &SAudioToolkitLoudnessMeterPanelWidget::HandleTileClicked, InRow)
			.OnContextMenuOpening(this, &SAudioToolkitLoudnessMeterPanelWidget::HandleTileViewContextMenuOpening);

		if (bValuesRow)
		{
			TileView->SetVisibility(TAttribute<EVisibility>::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::GetValuesRowVisibility));
		}
		else
		{
			TileView->SetItemWidth(TAttribute<float>::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::GetMeterTileWidth));
			TileView->SetItemHeight(TAttribute<float>::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::GetMeterTileHeight));
		}

		return TileView;
	}

	TSharedRef<SWidget> SAudioToolkitLoudnessMeterPanelWidget::MakeTileContent(EAudioToolkitLoudnessMetric InMetric, LoudnessMeterUtils::ERow InRow)
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		const TSharedRef<SWidget> Name = SNew(STextBlock)
			.Text(LoudnessMeterUtils::GetDisplayName(InMetric))
			.Font(this, &SAudioToolkitLoudnessMeterPanelWidget::GetNameFont)
			.AutoWrapText(true)
			.Justification(ETextJustify::Center);

		if (InRow == ERow::Values)
		{
			return SNew(SVerticalBox)

				// Top spacing
				+ SVerticalBox::Slot()
				.MinHeight(2.0f)
				.MaxHeight(2.0f)
				[
					SNew(SSpacer)
					.Size(FVector2D(ValueTileWidth, 2.0f))
				]

				// Readout
				+ SVerticalBox::Slot()
				.AutoHeight()
				.HAlign(HAlign_Center)
				[
					MakeReadout(InMetric, InRow)
				]

				// Name
				+ SVerticalBox::Slot()
				.MinHeight(24.0f)
				.MaxHeight(24.0f)
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				[
					Name
				]

				// Hold max toggle
				+ SVerticalBox::Slot()
				.AutoHeight()
				.HAlign(HAlign_Right)
				.VAlign(VAlign_Center)
				[
					MakeHoldMaxToggle(InMetric, InRow)
				];
		}

		return SNew(SVerticalBox)

			// Readout
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			[
				MakeReadout(InMetric, InRow)
			]

			// Bar
			+ SVerticalBox::Slot()
			.HAlign(HAlign_Center)
			[
				MakeMeter(InMetric)
			]

			// Name
			+ SVerticalBox::Slot()
			.AutoHeight()
			.MinHeight(28.0f)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			[
				Name
			]

			// Hold max toggle
			+ SVerticalBox::Slot()
			.AutoHeight()
			.MinHeight(20.0f)
			.HAlign(HAlign_Right)
			.VAlign(VAlign_Center)
			[
				MakeHoldMaxToggle(InMetric, InRow)
			];
	}

	TSharedRef<SWidget> SAudioToolkitLoudnessMeterPanelWidget::MakeReadout(EAudioToolkitLoudnessMetric InMetric, LoudnessMeterUtils::ERow InRow)
	{
		return SNew(SOverlay)

			// Size
			+ SOverlay::Slot()
			[
				SNew(SSpacer)
				.Size(FVector2D(46.0f, 28.0f))
			]

			// Number
			+ SOverlay::Slot()
			[
				SNew(STextBlock)
				.Text(this, &SAudioToolkitLoudnessMeterPanelWidget::GetLevelText, InMetric, InRow)
				.Font(this, &SAudioToolkitLoudnessMeterPanelWidget::GetValueFont)
				.ColorAndOpacity(this, &SAudioToolkitLoudnessMeterPanelWidget::GetReadoutColor, InMetric, InRow)
				.Justification(ETextJustify::Right)
			]

			// Units
			+ SOverlay::Slot()
			.VAlign(VAlign_Bottom)
			[
				SNew(STextBlock)
				.Text(this, &SAudioToolkitLoudnessMeterPanelWidget::GetUnitsText, InMetric)
				.Font(this, &SAudioToolkitLoudnessMeterPanelWidget::GetUnitsFont)
				.ColorAndOpacity(this, &SAudioToolkitLoudnessMeterPanelWidget::GetReadoutColor, InMetric, InRow)
				.Justification(ETextJustify::Right)
			];
	}

	TSharedRef<SWidget> SAudioToolkitLoudnessMeterPanelWidget::MakeMeter(EAudioToolkitLoudnessMetric InMetric)
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		const int32 MetricIndex = ToIndex(InMetric);

		const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget)
			.Settings(MakeMeterSettings(InMetric));

		// Pruned of the bars whose tiles are gone, so the list stays as long as the live bars.
		MeterWidgets[MetricIndex].RemoveAll([](const TWeakPtr<SAudioToolkitMeterWidget>& InMeter)
		{
			return !InMeter.IsValid();
		});

		MeterWidgets[MetricIndex].Add(Meter);
		RefreshMeterValues(InMetric, *Meter);

		return Meter;
	}

	TSharedRef<SWidget> SAudioToolkitLoudnessMeterPanelWidget::MakeHoldMaxToggle(EAudioToolkitLoudnessMetric InMetric, LoudnessMeterUtils::ERow InRow)
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		if (!LoudnessMeterUtils::SupportsHoldMax(InMetric))
		{
			return SNullWidget::NullWidget;
		}

		return SNew(SCheckBox)
			.ToolTipText(LOCTEXT("HoldMaxToolTip", "Enable to hold the max value for this loudness metric"))
			.Style(&FCoreStyle::Get().GetWidgetStyle<FCheckBoxStyle>("RadioButton"))
			// Bound weakly: the drag preview reuses the tile content and can outlive the panel.
			.IsChecked(TAttribute<ECheckBoxState>::CreateSPLambda(this, [this, InMetric, InRow]()
			{
				return IsHoldMax(LoudnessMeterUtils::GetDisplaySettings(Settings, InMetric), InRow) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
			}))
			.OnCheckStateChanged(FOnCheckStateChanged::CreateSPLambda(this, [this, InMetric, InRow](ECheckBoxState InNewState)
			{
				bool& bHoldMax = GetHoldMax(LoudnessMeterUtils::GetDisplaySettings(Settings, InMetric), InRow);
				bHoldMax = !bHoldMax;

				CommitSettingsEdit();
			}))
			[
				SNew(STextBlock)
				.ColorAndOpacity(TAttribute<FSlateColor>::CreateSPLambda(this, [this, InMetric, InRow]()
				{
					return FSlateColor(IsHoldMax(LoudnessMeterUtils::GetDisplaySettings(Settings, InMetric), InRow) ? FLinearColor(FColor::Yellow) : FLinearColor(FColor::Silver));
				}))
				.Font(FStyleDefaults::GetFontInfo(7))
				.Text(LOCTEXT("HoldMax", "Max"))
			];
	}

	TSharedRef<SWidget> SAudioToolkitLoudnessMeterPanelWidget::BuildOptionsMenu()
	{
		using namespace MenuEntryHelpers;
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		// Stays open after a click, so several settings can be changed in one go.
		constexpr bool bCloseWindowAfterMenuSelection = false;
		constexpr bool bCloseSelfOnly = false;
		constexpr bool bSearchable = true;

		FMenuBuilder MenuBuilder(bCloseWindowAfterMenuSelection, nullptr, nullptr, bCloseSelfOnly, &FCoreStyle::Get(), bSearchable);

		// A number applies live while it changes; the host hears about it once it is committed.
		const auto AddSettingsSpinBox = [this, &MenuBuilder](FAudioToolkitSpinBoxMenuEntryParams InParams, const TFunction<void(float)>& InSetValue)
		{
			InParams.OnValueChanged = SSpinBox<float>::FOnValueChanged::CreateSPLambda(this, [this, InSetValue](float InValue)
			{
				InSetValue(InValue);
				ApplySettingsEdit();
			});

			InParams.OnEditFinished = FSimpleDelegate::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::NotifySettingsChanged);

			AddSpinBoxMenuEntry(InParams, MenuBuilder);
		};

		MenuBuilder.BeginSection("LoudnessScale", LOCTEXT("LoudnessScaleSection", "Loudness Scale"));
		{
			// Range
			AddSettingsSpinBox(
				FAudioToolkitSpinBoxMenuEntryParams{
					.Label            = LOCTEXT("ScaleRangeLabel", "Range"),
					.ToolTip          = LOCTEXT("ScaleRangeToolTip", "Range of the loudness meter scale in LUFS"),
					.MinValue         = 10.0f,
					.MaxValue         = 70.0f,
					.Delta            = 1.0f,
					.FractionalDigits = 0,
					.Value            = static_cast<float>(Settings.ScaleRange),
					.ResetValue       = TOptional<float>(static_cast<float>(LoudnessMeterPanelWidgetSettingsDefaults::ScaleRange)) },
				[this](float InValue)
				{
					Settings.ScaleRange = FMath::RoundToInt32(InValue);
				});

			// Offset
			AddSettingsSpinBox(
				FAudioToolkitSpinBoxMenuEntryParams{
					.Label            = LOCTEXT("ScaleOffsetLabel", "Offset"),
					.ToolTip          = LOCTEXT("ScaleOffsetToolTip", "Offset of the loudness meter scale in LUFS"),
					.MinValue         = -10.0f,
					.MaxValue         = 30.0f,
					.Delta            = 1.0f,
					.FractionalDigits = 0,
					.Value            = static_cast<float>(Settings.ScaleOffset),
					.ResetValue       = TOptional<float>(static_cast<float>(LoudnessMeterPanelWidgetSettingsDefaults::ScaleOffset)) },
				[this](float InValue)
				{
					Settings.ScaleOffset = FMath::RoundToInt32(InValue);
				});

			// Relative scale
			AddCheckBoxMenuEntry(
				FAudioToolkitCheckBoxMenuEntryParams{
					.Label            = LOCTEXT("RelativeScaleLabel", "Relative Scale"),
					.ToolTip          = LOCTEXT("RelativeScaleToolTip", "Display loudness values relative to the loudness target"),
					.IsChecked        = TAttribute<bool>::CreateSPLambda(this, [this]()
					{
						return Settings.bRelativeScale;
					}),
					.OnCheckedChanged = TDelegate<void(bool)>::CreateSPLambda(this, [this](bool bInChecked)
					{
						Settings.bRelativeScale = bInChecked;
						CommitSettingsEdit();
					}),
					.ResetValue       = TOptional<bool>(LoudnessMeterPanelWidgetSettingsDefaults::bRelativeScale) },
				MenuBuilder);
		}
		MenuBuilder.EndSection();

		MenuBuilder.BeginSection("ReferenceLevels", LOCTEXT("ReferenceLevelsSection", "Reference Levels"));
		{
			// Target
			AddSettingsSpinBox(
				FAudioToolkitSpinBoxMenuEntryParams{
					.Label            = LOCTEXT("TargetLabel", "Loudness Target"),
					.ToolTip          = LOCTEXT("TargetToolTip", "Target loudness level in LUFS"),
					.MinValue         = -60.0f,
					.MaxValue         = 30.0f,
					.Delta            = 1.0f,
					.FractionalDigits = 0,
					.Value            = static_cast<float>(Settings.Target),
					.ResetValue       = TOptional<float>(static_cast<float>(LoudnessMeterPanelWidgetSettingsDefaults::Target)) },
				[this](float InValue)
				{
					Settings.Target = FMath::RoundToInt32(InValue);
				});

			// True peak limit
			AddSettingsSpinBox(
				FAudioToolkitSpinBoxMenuEntryParams{
					.Label            = LOCTEXT("TruePeakLimitMenuLabel", "True Peak Limit"),
					.ToolTip          = LOCTEXT("TruePeakLimitMenuToolTip", "Maximum allowed true peak level in dBTP"),
					.MinValue         = -60.0f,
					.MaxValue         = 30.0f,
					.Delta            = 0.5f,
					.FractionalDigits = 1,
					.Value            = Settings.TruePeakLimit,
					.ResetValue       = TOptional<float>(LoudnessMeterPanelWidgetSettingsDefaults::TruePeakLimit) },
				[this](float InValue)
				{
					Settings.TruePeakLimit = InValue;
				});

			// Target color
			AddColorMenuEntry(FAudioToolkitColorMenuEntryParams{
				.Label                 = LOCTEXT("TargetColorLabel", "Loudness Target / True Peak Limit Color"),
				.ToolTip               = LOCTEXT("TargetColorToolTip", "Color used for the target and true peak limit indicators"),
				.Color                 = TAttribute<FLinearColor>::CreateSPLambda(this, [this]()
				{
					return Settings.TargetColor;
				}),
				.OnColorCommitted      = FOnLinearColorValueChanged::CreateSPLambda(this, [this](FLinearColor InColor)
				{
					Settings.TargetColor = InColor;
					ApplySettingsEdit();
				}),
				.OnColorEditFinished   = FSimpleDelegate::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::NotifySettingsChanged),
				.ResetColor            = TOptional<FLinearColor>(LoudnessMeterPanelWidgetSettingsDefaults::GetDefaultTargetColor()),
				.bOnlyRefreshOnMouseUp = true }, AsShared(), MenuBuilder);
		}
		MenuBuilder.EndSection();

		MenuBuilder.BeginSection("LayoutOptions", LOCTEXT("LayoutOptionsSection", "Layout Options"));
		{
			// Timer
			AddCheckBoxMenuEntry(
				FAudioToolkitCheckBoxMenuEntryParams{
					.Label            = LOCTEXT("TimerLabel", "Integrated Loudness Timer"),
					.ToolTip          = LOCTEXT("TimerToolTip", "Display the elapsed time since the last loudness analysis reset"),
					.IsChecked        = TAttribute<bool>::CreateSPLambda(this, [this]()
					{
						return Settings.bShowTimer;
					}),
					.OnCheckedChanged = TDelegate<void(bool)>::CreateSPLambda(this, [this](bool bInChecked)
					{
						Settings.bShowTimer = bInChecked;
						CommitSettingsEdit();
					}),
					.ResetValue       = TOptional<bool>(LoudnessMeterPanelWidgetSettingsDefaults::bShowTimer) },
				MenuBuilder);

			// One submenu per metric
			for (const FMetricItemRef& MetricItem : MetricItems)
			{
				const EAudioToolkitLoudnessMetric Metric = MetricItem->Metric;

				AddSubMenuEntry(
					LoudnessMeterUtils::GetDisplayName(Metric),
					FNewMenuDelegate::CreateSPLambda(this, [this, Metric](FMenuBuilder& OutSubMenuBuilder)
					{
						for (const ERow Row : { ERow::Values, ERow::Meters })
						{
							AddCheckBoxMenuEntry(
								FAudioToolkitCheckBoxMenuEntryParams{
									.Label            = Row == ERow::Values ? LOCTEXT("ShowValueLabel", "Show Value") : LOCTEXT("ShowMeterLabel", "Show Meter"),
									.IsChecked        = TAttribute<bool>::CreateSPLambda(this, [this, Metric, Row]()
									{
										return LoudnessMeterUtils::IsShownInRow(Settings, Metric, Row);
									}),
									.OnCheckedChanged = TDelegate<void(bool)>::CreateSPLambda(this, [this, Metric, Row](bool bInChecked)
									{
										GetShowInRow(LoudnessMeterUtils::GetDisplaySettings(Settings, Metric), Row) = bInChecked;
										CommitSettingsEdit();
									}),
									.ResetValue       = TOptional<bool>(LoudnessMeterUtils::IsShownInRow(FAudioToolkitLoudnessMeterPanelWidgetSettings(), Metric, Row)) },
								OutSubMenuBuilder);
						}

						AddColorMenuEntry(FAudioToolkitColorMenuEntryParams{
							.Label                 = LOCTEXT("MetricColorLabel", "Color"),
							.Color                 = TAttribute<FLinearColor>::CreateSPLambda(this, [this, Metric]()
							{
								return LoudnessMeterUtils::GetDisplaySettings(Settings, Metric).Color;
							}),
							.OnColorCommitted      = FOnLinearColorValueChanged::CreateSPLambda(this, [this, Metric](FLinearColor InColor)
							{
								LoudnessMeterUtils::GetDisplaySettings(Settings, Metric).Color = InColor;
								ApplySettingsEdit();
							}),
							.OnColorEditFinished   = FSimpleDelegate::CreateSP(this, &SAudioToolkitLoudnessMeterPanelWidget::NotifySettingsChanged),
							.ResetColor            = TOptional<FLinearColor>(LoudnessMeterUtils::GetDisplaySettings(FAudioToolkitLoudnessMeterPanelWidgetSettings(), Metric).Color),
							.bOnlyRefreshOnMouseUp = true }, AsShared(), OutSubMenuBuilder);
					}),
					MenuBuilder);
			}
		}
		MenuBuilder.EndSection();

		return MenuBuilder.MakeWidget();
	}

	void SAudioToolkitLoudnessMeterPanelWidget::ApplySettingsEdit()
	{
		RefreshTileItems();
		RefreshMeters(EMeterRestyle::Always);
	}

	void SAudioToolkitLoudnessMeterPanelWidget::CommitSettingsEdit()
	{
		ApplySettingsEdit();
		NotifySettingsChanged();
	}

	void SAudioToolkitLoudnessMeterPanelWidget::NotifySettingsChanged() const
	{
		OnSettingsChanged.ExecuteIfBound(Settings);
	}

	void SAudioToolkitLoudnessMeterPanelWidget::RefreshTileItems()
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		const auto ListItems = [this](ERow InRow)
		{
			TArray<FMetricItemRef> Items;

			for (const EAudioToolkitLoudnessMetric Metric : LoudnessMeterUtils::GetDisplayedMetrics(Settings, InRow))
			{
				Items.Add(MetricItems[ToIndex(Metric)]);
			}

			return Items;
		};

		ValueTileItems = ListItems(ERow::Values);
		MeterTileItems = ListItems(ERow::Meters);

		// Deferred to the views' next tick, so a drop that changed the rows finishes on the tiles it started on.
		if (ValuesTileView.IsValid())
		{
			ValuesTileView->RequestListRefresh();
		}

		if (MetersTileView.IsValid())
		{
			MetersTileView->RequestListRefresh();
		}
	}

	FAudioToolkitMeterWidgetSettings SAudioToolkitLoudnessMeterPanelWidget::MakeMeterSettings(EAudioToolkitLoudnessMetric InMetric) const
	{
		const FAudioToolkitLoudnessMetricDisplaySettings& DisplaySettings = LoudnessMeterUtils::GetDisplaySettings(Settings, InMetric);
		const FFloatInterval ScaleRange = LoudnessMeterUtils::ComputeScaleRange(InMetric, Settings);
		const TOptional<float> ReferenceLevel = LoudnessMeterUtils::GetDisplayedReferenceLevel(InMetric, Settings);
		const FMeterStyleKey StyleKey = MakeMeterStyleKey(InMetric);

		// Thin reference and peak lines, as the Audio Insights loudness meter draws them.
		constexpr float LineThickness = 1.0f;

		FAudioToolkitMeterWidgetSettings MeterSettings;
		MeterSettings.BarBackground = Settings.BarBackground;
		MeterSettings.Bar = FAudioToolkitFillPainterSettings(DisplaySettings.Color);
		MeterSettings.PeakThickness = LineThickness;
		MeterSettings.ClippingThickness = LineThickness;
		MeterSettings.CornerRadius = Settings.BarCornerRadius;
		MeterSettings.Ruler = Settings.Ruler;
		MeterSettings.DesiredSize = Settings.BarSize;

		// The panel draws the readout, the name and the title itself.
		MeterSettings.Behavior.bShowLabel = false;
		MeterSettings.bShowChannelNames = false;
		MeterSettings.bLabelDisplaysPeak = false;
		MeterSettings.Title.Title = FText::GetEmpty();

		// The bar's travel is the level on the metric's scale, in displayed units.
		MeterSettings.Behavior.Mapping = EAudioToolkitValueMapping::Linear;
		MeterSettings.Behavior.RangeStart = ScaleRange.Min;
		MeterSettings.Behavior.RangeEnd = ScaleRange.Max;

		MeterSettings.bShowClipping = ReferenceLevel.IsSet() && ScaleRange.Contains(ReferenceLevel.GetValue());
		MeterSettings.ClippingColor = Settings.TargetColor;

		MeterSettings.bShowPeak = StyleKey.bShowPeak;
		MeterSettings.PeakColor = StyleKey.bPeakAboveReference ? FLinearColor::Red : DisplaySettings.Color.CopyWithNewOpacity(1.0f);

		return MeterSettings;
	}

	SAudioToolkitLoudnessMeterPanelWidget::FMeterStyleKey SAudioToolkitLoudnessMeterPanelWidget::MakeMeterStyleKey(EAudioToolkitLoudnessMetric InMetric) const
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		const TOptional<float>& MaxLevel = MaxLevels[ToIndex(InMetric)];
		const bool bShowPeak = MaxLevel.IsSet() && MaxLevel.GetValue() > LoudnessMeterUtils::MinusInfinityLevel;

		return FMeterStyleKey{
			.bShowPeak           = bShowPeak,
			.bPeakAboveReference = bShowPeak && LoudnessMeterUtils::IsAboveReference(InMetric, MaxLevel.GetValue(), Settings) };
	}

	void SAudioToolkitLoudnessMeterPanelWidget::RefreshMeterValues(EAudioToolkitLoudnessMetric InMetric, SAudioToolkitMeterWidget& InMeter) const
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		const FFloatInterval ScaleRange = LoudnessMeterUtils::ComputeScaleRange(InMetric, Settings);

		const TOptional<float> ReferenceLevel = LoudnessMeterUtils::GetDisplayedReferenceLevel(InMetric, Settings);
		InMeter.SetClippingValue(ReferenceLevel.IsSet() ? ToTravel(ReferenceLevel.GetValue(), ScaleRange) : 1.0f);

		// The loudness range bar spans its bounds; the other bars rise from the bottom of the scale.
		if (InMetric == EAudioToolkitLoudnessMetric::LoudnessRange)
		{
			const TOptional<FFloatInterval>& LoudnessRange = LatestValues.LoudnessRange;
			const float BarStart = LoudnessRange.IsSet() ? ToTravel(LoudnessMeterUtils::ToDisplayedLoudness(LoudnessRange->Min, Settings), ScaleRange) : 0.0f;
			const float BarEnd = LoudnessRange.IsSet() ? ToTravel(LoudnessMeterUtils::ToDisplayedLoudness(LoudnessRange->Max, Settings), ScaleRange) : 0.0f;

			InMeter.SetValueStarts(MakeArrayView(&BarStart, 1));
			InMeter.SetValues(MakeArrayView(&BarEnd, 1));

			return;
		}

		const TOptional<float> Level = GetDisplayedLevel(InMetric, ERow::Meters);
		const TOptional<float>& MaxLevel = MaxLevels[ToIndex(InMetric)];

		const float BarEnd = Level.IsSet() ? ToTravel(LoudnessMeterUtils::ToDisplayedLevel(Level.GetValue(), InMetric, Settings), ScaleRange) : 0.0f;
		const float PeakPosition = MaxLevel.IsSet() ? ToTravel(LoudnessMeterUtils::ToDisplayedLevel(MaxLevel.GetValue(), InMetric, Settings), ScaleRange) : 0.0f;

		InMeter.SetValues(MakeArrayView(&BarEnd, 1));
		InMeter.SetPeakValues(MakeArrayView(&PeakPosition, 1));
	}

	void SAudioToolkitLoudnessMeterPanelWidget::RefreshMeters(EMeterRestyle InRestyle)
	{
		for (int32 MetricIndex = 0; MetricIndex < LoudnessMeterUtils::NumMetrics; ++MetricIndex)
		{
			const EAudioToolkitLoudnessMetric Metric = static_cast<EAudioToolkitLoudnessMetric>(MetricIndex);
			const FMeterStyleKey StyleKey = MakeMeterStyleKey(Metric);
			const bool bRestyle = InRestyle == EMeterRestyle::Always || StyleKey != AppliedMeterStyleKeys[MetricIndex];

			const TOptional<FAudioToolkitMeterWidgetSettings> MeterSettings = bRestyle ? TOptional<FAudioToolkitMeterWidgetSettings>(MakeMeterSettings(Metric)) : TOptional<FAudioToolkitMeterWidgetSettings>();

			for (const TWeakPtr<SAudioToolkitMeterWidget>& MeterWeak : MeterWidgets[MetricIndex])
			{
				if (const TSharedPtr<SAudioToolkitMeterWidget> Meter = MeterWeak.Pin())
				{
					if (MeterSettings.IsSet())
					{
						Meter->SetSettings(MeterSettings.GetValue());
					}

					RefreshMeterValues(Metric, *Meter);
				}
			}

			AppliedMeterStyleKeys[MetricIndex] = StyleKey;
		}
	}

	void SAudioToolkitLoudnessMeterPanelWidget::HandleSetShowItem(const FMetricItemRef& InItem, bool bInShow, LoudnessMeterUtils::ERow InRow)
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		FAudioToolkitLoudnessMetricDisplaySettings& DisplaySettings = LoudnessMeterUtils::GetDisplaySettings(Settings, InItem->Metric);
		bool& bShow = GetShowInRow(DisplaySettings, InRow);

		if (bShow == bInShow)
		{
			return;
		}

		bShow = bInShow;

		// A tile moved from the other row keeps holding its max, or not, as it did there.
		if (bInShow)
		{
			const ERow OtherRow = InRow == ERow::Values ? ERow::Meters : ERow::Values;
			GetHoldMax(DisplaySettings, InRow) = GetHoldMax(DisplaySettings, OtherRow);
		}

		ApplySettingsEdit();
	}

	void SAudioToolkitLoudnessMeterPanelWidget::HandleReorderItems(const FMetricItemRef& InItemDroppedOnto, bool bInInsertAfter, const FMetricItemRef& InDraggedItem, LoudnessMeterUtils::ERow InRow)
	{
		LoudnessMeterUtils::MoveMetric(LoudnessMeterUtils::GetOrder(Settings, InRow), InDraggedItem->Metric, InItemDroppedOnto->Metric, bInInsertAfter);

		ApplySettingsEdit();
	}

	void SAudioToolkitLoudnessMeterPanelWidget::HandleTileClicked(FMetricItemRef InItem, LoudnessMeterUtils::ERow InRow)
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		if (IsHoldMax(LoudnessMeterUtils::GetDisplaySettings(Settings, InItem->Metric), InRow))
		{
			ResetMaxLevel(InItem->Metric);
		}
	}

	TSharedPtr<SWidget> SAudioToolkitLoudnessMeterPanelWidget::HandleTileViewContextMenuOpening()
	{
		if (Settings.OptionsMenu != EAudioToolkitLoudnessMeterOptionsMenu::ContextMenu)
		{
			return TSharedPtr<SWidget>();
		}

		return BuildOptionsMenu();
	}

	FText SAudioToolkitLoudnessMeterPanelWidget::GetLevelText(EAudioToolkitLoudnessMetric InMetric, LoudnessMeterUtils::ERow InRow) const
	{
		return LoudnessMeterUtils::FormatLevelText(InMetric, GetDisplayedLevel(InMetric, InRow), Settings);
	}

	FText SAudioToolkitLoudnessMeterPanelWidget::GetUnitsText(EAudioToolkitLoudnessMetric InMetric) const
	{
		return LoudnessMeterUtils::GetUnitsText(InMetric, Settings);
	}

	FSlateColor SAudioToolkitLoudnessMeterPanelWidget::GetReadoutColor(EAudioToolkitLoudnessMetric InMetric, LoudnessMeterUtils::ERow InRow) const
	{
		const TOptional<float> Level = GetDisplayedLevel(InMetric, InRow);

		if (Level.IsSet() && LoudnessMeterUtils::IsAboveReference(InMetric, Level.GetValue(), Settings))
		{
			return FLinearColor::Red;
		}

		return LoudnessMeterUtils::GetDisplaySettings(Settings, InMetric).Color.CopyWithNewOpacity(1.0f);
	}

	FText SAudioToolkitLoudnessMeterPanelWidget::GetAnalysisTimeText() const
	{
		return FText::AsTimespan(FTimespan::FromSeconds(LatestValues.AnalysisTimeSeconds));
	}

	FText SAudioToolkitLoudnessMeterPanelWidget::GetTargetText() const
	{
		return FText::Format(LOCTEXT("TargetLoudnessValue", "{0} LUFS"), FText::AsNumber(Settings.Target));
	}

	FText SAudioToolkitLoudnessMeterPanelWidget::GetTruePeakLimitText() const
	{
		const FNumberFormattingOptions NumberFormattingOptions = FNumberFormattingOptions()
			.SetMinimumFractionalDigits(1)
			.SetMaximumFractionalDigits(1);

		return FText::Format(LOCTEXT("TruePeakLimitValue", "{0} dB"), FText::AsNumber(Settings.TruePeakLimit, &NumberFormattingOptions));
	}

	FSlateFontInfo SAudioToolkitLoudnessMeterPanelWidget::GetValueFont() const
	{
		return ValueControlSettingsUtils::ResolveTextFont(Settings.ValueFont);
	}

	FSlateFontInfo SAudioToolkitLoudnessMeterPanelWidget::GetUnitsFont() const
	{
		return ValueControlSettingsUtils::ResolveTextFont(Settings.UnitsFont);
	}

	FSlateFontInfo SAudioToolkitLoudnessMeterPanelWidget::GetNameFont() const
	{
		return ValueControlSettingsUtils::ResolveTextFont(Settings.NameFont);
	}

	EVisibility SAudioToolkitLoudnessMeterPanelWidget::GetTimerVisibility() const
	{
		return Settings.bShowTimer ? EVisibility::Visible : EVisibility::Collapsed;
	}

	EVisibility SAudioToolkitLoudnessMeterPanelWidget::GetSettingsButtonVisibility() const
	{
		return Settings.OptionsMenu == EAudioToolkitLoudnessMeterOptionsMenu::SettingsButton ? EVisibility::Visible : EVisibility::Collapsed;
	}

	EVisibility SAudioToolkitLoudnessMeterPanelWidget::GetValuesRowVisibility() const
	{
		// Kept while a bar tile is dragged, so it can be dropped onto an empty values row.
		const bool bMeterBeingDragged = MetersTileView.IsValid() && MetersTileView->HasDragDropOperation();

		return (bMeterBeingDragged || !ValueTileItems.IsEmpty()) ? EVisibility::Visible : EVisibility::Collapsed;
	}

	float SAudioToolkitLoudnessMeterPanelWidget::GetMeterTileWidth() const
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		// MeterTileWidth fits the default bar and its ruler; a wider bar widens the tile by the difference.
		const float ExtraBarWidth = static_cast<float>(Settings.BarSize.X - LoudnessMeterPanelWidgetSettingsDefaults::BarSize.X);

		return MeterTileWidth + FMath::Max(ExtraBarWidth, 0.0f);
	}

	float SAudioToolkitLoudnessMeterPanelWidget::GetMeterTileHeight() const
	{
		using namespace SAudioToolkitLoudnessMeterPanelWidgetPrivate;

		if (!MetersTileView.IsValid())
		{
			return MeterTileMinHeight;
		}

		// The bars share the row's height, one line of tiles per row of the panel's width.
		const FVector2f PanelSize = MetersTileView->GetTickSpaceGeometry().GetLocalSize();
		const int32 NumTilesPerLine = FMath::Max(1, FMath::FloorToInt32(PanelSize.X / GetMeterTileWidth()));
		const int32 NumLines = FMath::Max(1, FMath::DivideAndRoundUp(MeterTileItems.Num(), NumTilesPerLine));

		return FMath::Max(PanelSize.Y / static_cast<float>(NumLines), MeterTileMinHeight);
	}
}

#undef LOCTEXT_NAMESPACE
