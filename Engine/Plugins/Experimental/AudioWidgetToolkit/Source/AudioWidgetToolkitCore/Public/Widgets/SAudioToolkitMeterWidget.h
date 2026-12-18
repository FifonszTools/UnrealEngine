// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "DataSources/AudioToolkitMeterChannelLevels.h"
#include "Interfaces/IAudioDataReceiver.h"
#include "Interfaces/IAudioDataValueProvider.h"
#include "Internationalization/Text.h"
#include "Layout/Margin.h"
#include "Layout/Visibility.h"
#include "Math/Interval.h"
#include "Misc/Optional.h"
#include "Settings/AudioToolkitMeterChannel.h"
#include "Settings/AudioToolkitMeterWidgetSettings.h"
#include "Styling/SlateBrush.h"
#include "Templates/Function.h"
#include "Utils/AudioToolkitValueMapper.h"
#include "Widgets/SCompoundWidget.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

class SGridPanel;
class STextBlock;

namespace UE::Audio::WidgetToolkit
{
	class IAudioToolkitProceduralFill;
	class SAudioToolkitFillWidget;
	class SAudioToolkitMeterBarWidget;
	class SAudioToolkitRulerWidget;
	class SAudioToolkitValueTextWidget;

	template <typename T>
	class TAudioToolkitValueProvider;

	// Fired with the channel and its new normalized level when the user commits a typed value into an editable readout.
	DECLARE_DELEGATE_TwoParams(FOnAudioToolkitMeterValueCommitted, int32 /*InChannelIndex*/, float /*InNormalizedValue*/);

	// Fired with every bar's normalized travel position, in channel order, when any of them changes.
	DECLARE_DELEGATE_OneParam(FOnAudioToolkitMeterBarPositionsChanged, TConstArrayView<float> /*InBarPositions*/);

	// Fired with the edited settings once an edit made in the options menu is done, so the owner can save them.
	DECLARE_DELEGATE_OneParam(FOnAudioToolkitMeterSettingsChanged, const FAudioToolkitMeterWidgetSettings& /*InSettings*/);

	/**
	 * A level meter composed of one core bar per channel, a shared ruler, and a value readout per channel (read-only by
	 * default). Vertical by default: bars side by side with their readouts and names below; horizontal stacks one row per
	 * channel. A single channel without a name is the plain one-bar meter. The channels alone set the number of bars;
	 * levels fill as many bars as they cover. Levels arrive normalized (0..1, the envelope's linear amplitude); the shared
	 * value mapping alone decides the displayed values, so the readouts and the ruler always agree with the bars.
	 */
	class SAudioToolkitMeterWidget
		: public SCompoundWidget
		, public IAudioDataReceiver<float>
		, public IAudioDataReceiver<FAudioToolkitMeterChannelLevels>
	{
	public:
		SLATE_BEGIN_ARGS(SAudioToolkitMeterWidget)
			: _Channels({ FAudioToolkitMeterChannel() })
			, _EnableOptionsMenu(false)
		{}
			SLATE_ARGUMENT(FAudioToolkitMeterWidgetSettings, Settings)

			// One entry per bar, in channel order; one silent unnamed channel by default.
			SLATE_ARGUMENT(TArray<FAudioToolkitMeterChannel>, Channels)

			// Whether a right click opens the options menu (scale range and step, scale visibility and side). Off by
			// default, so a meter in a game UI takes no right click.
			SLATE_ARGUMENT(bool, EnableOptionsMenu)

			// Provider this widget publishes the first channel's normalized bar position into. Supply one owned by a
			// persistent object so receiver registrations survive Slate rebuilds; when null, the widget creates its own.
			SLATE_ARGUMENT(TSharedPtr<TAudioToolkitValueProvider<float>>, ValueProvider)

			// Fired with the channel and its new normalized level when the user commits a typed value into an editable readout.
			SLATE_EVENT(FOnAudioToolkitMeterValueCommitted, OnValueCommitted)

			// Fired with every bar's normalized travel position, in channel order, when any of them changes.
			SLATE_EVENT(FOnAudioToolkitMeterBarPositionsChanged, OnBarPositionsChanged)

			// Fired with the edited settings once an edit made in the options menu is done: a toggle, or a committed number.
			SLATE_EVENT(FOnAudioToolkitMeterSettingsChanged, OnSettingsChanged)
		SLATE_END_ARGS()

		UE_API void Construct(const FArguments& InArgs);

		// Pushes the style, ruler, layout, and behavior settings, reconfigures the mapping, and re-derives the display.
		UE_API void SetSettings(const FAudioToolkitMeterWidgetSettings& InSettings);

		// The settings the options menu's reset buttons restore; the struct defaults until set.
		UE_API void SetResetSettings(const FAudioToolkitMeterWidgetSettings& InResetSettings);

		// The settings with the user's edits from the options menu.
		UE_API const FAudioToolkitMeterWidgetSettings& GetSettings() const;

		// Sets the bars (one per entry), their names, levels, and peaks. Rebuilds the layout only when the number of bars, or
		// whether names show, changes.
		UE_API void SetChannels(TConstArrayView<FAudioToolkitMeterChannel> InChannels);

		UE_API int32 GetNumChannels() const;

		// The name a channel shows: its name, or its number counted from 1.
		UE_API FText GetChannelDisplayName(int32 InChannelIndex) const;

		// Sets the normalized levels (0..1) of the first channels, as many as both hold; the number of bars stays. Decibels
		// mapping reads each as linear amplitude, the other mappings as the bar's travel. Non-finite input reads as 0.
		UE_API void SetValues(TConstArrayView<float> InNormalizedValues);

		// Sets the normalized peak levels (0..1) of the first channels for the peak lines and, optionally, the readouts, as
		// many as both hold. Non-finite input reads as 0.
		UE_API void SetPeakValues(TConstArrayView<float> InNormalizedPeaks);

		// Sets the normalized levels (0..1) the first channels' bars start from, read like the levels, so a bar spans a range
		// (a loudness range from its lower bound); 0 fills from the travel start. Non-finite input reads as 0.
		UE_API void SetValueStarts(TConstArrayView<float> InNormalizedStarts);

		// The travel span (0..1) a channel's bar fills: from its start to its level, and empty while the level is under a set start.
		UE_API FFloatInterval GetBarFillRange(int32 InChannelIndex) const;

		// Sets the normalized clipping level (0..1) every channel's clipping line marks; non-finite input reads as 0.
		UE_API void SetClippingValue(float InNormalizedClipping);

		// Custom-mode mapping function of travel f: [0,1] -> value, whose output defines the range (see
		// FAudioToolkitValueMapper). Null resets to the identity mapping.
		UE_API void SetCustomMapping(TFunction<float(float)> InMappingFunction);

		// Marks the bars' brush fills as animated (materials rather than static textures), so the bars repaint continuously.
		UE_API void SetAnimatedFill(bool bInAnimatedFill);

		// Marks the background's brush as an animated material, so it repaints continuously.
		UE_API void SetBackgroundAnimated(bool bInAnimated);

		// Overrides the bar fill brush of the first channels, as many as given; the other channels use the settings' bar brush.
		UE_API void SetChannelBarBrushes(TConstArrayView<FSlateBrush> InBrushes);

		// Makes each bar its own procedural fill content, sized to that bar, now and for bars added later. Unset disengages it.
		UE_API void SetProceduralFillFactory(const TFunction<TSharedRef<IAudioToolkitProceduralFill>()>& InProceduralFillFactory);

		// Provider fanning out the first channel's normalized bar position whenever it changes. Game-thread producer.
		UE_API TSharedRef<IAudioDataValueProvider<float>> GetValueProvider() const;

		// IAudioDataReceiver interface overrides
		// Game thread only, as the levels go straight into Slate state; register inline only with a game-thread provider.
		// A provider on another thread feeds the meter through a TAudioThreadSafeDataReceiver read on the game thread.

		// One level, for the first channel.
		UE_API virtual void SetData(const float& InValue) override;

		// One level and one peak per source channel; source channel i fills bar i, source channels past the bars are not shown,
		// and bars past the source channels show silence.
		UE_API virtual void SetData(const FAudioToolkitMeterChannelLevels& InData) override;

		// SWidget interface overrides
		UE_API virtual FReply OnMouseButtonUp(const FGeometry& InGeometry, const FPointerEvent& InMouseEvent) override;

	private:
		struct FChannelWidgets
		{
			TSharedPtr<SAudioToolkitMeterBarWidget> Bar;
			TSharedPtr<SAudioToolkitValueTextWidget> ValueLabel;

			// Wraps ValueLabel, centering it on the bar's cell while letting it overflow into the ruler's.
			TSharedPtr<SWidget> ReadoutPanel;

			TSharedPtr<STextBlock> Name;
		};

		// Layout inputs a ChildSlot arrangement is built for.
		struct FLayoutKey
		{
			bool operator==(const FLayoutKey& InOther) const = default;

			EOrientation Orientation = Orient_Vertical;
			EAudioToolkitRulerSide RulerSide = RulerSettingsDefaults::Side;
			EAudioToolkitValueControlLabelPosition LabelPosition = EAudioToolkitValueControlLabelPosition::Head;
			EAudioToolkitValueControlLabelPosition TitlePosition = EAudioToolkitValueControlLabelPosition::Head;
			int32 NumChannels = 0;
			bool bShowNames = false;
			float ChannelSpacing = 0.0f;
		};

		// Stores the channels' names, levels, and peaks and creates or drops channel widgets to match; leaves the layout alone.
		void StoreChannels(TConstArrayView<FAudioToolkitMeterChannel> InChannels);

		FChannelWidgets MakeChannelWidgets(int32 InChannelIndex);

		// Pushes the bar, readout, and name styles into one channel's widgets, with the channel's bar brush override if any.
		void ApplySettingsToChannel(const FChannelWidgets& InChannel, int32 InChannelIndex) const;

		// A new bar's own procedural fill content; null while no factory is set.
		TSharedPtr<IAudioToolkitProceduralFill> MakeBarProceduralFill() const;

		// Re-slots the title, bars, ruler, readouts, and names; skips when the layout inputs match what ChildSlot was
		// last built for.
		void RebuildLayout();

		// Bars side by side with the ruler beside them; readouts above or below the bars, names below.
		void BuildVerticalGrid(SGridPanel& InGrid) const;

		// One row per channel (name, readout, bar, readout), with the ruler above or below the bars.
		void BuildHorizontalGrid(SGridPanel& InGrid) const;

		// Copies the mapper into the ruler, refreshes the readouts' grid and width, and re-derives the display.
		void HandleMappingChanged();

		// Maps each channel's level, peak, and the clipping level into its bar and readout; publishes the bar positions
		// when they changed.
		void RefreshDisplayedValues();

		void HandleTextCommitted(float InTypedValue, int32 InChannelIndex);

		TSharedRef<SWidget> BuildOptionsMenu();

		// Applies an edit from the options menu to a copy of the settings and pushes it; CommitSettingsEdit also tells the
		// owner the edit is done.
		void ApplySettingsEdit(TFunctionRef<void(FAudioToolkitMeterWidgetSettings&)> InEdit);
		void CommitSettingsEdit(TFunctionRef<void(FAudioToolkitMeterWidgetSettings&)> InEdit);

		// Whether the channels show their names: on in the settings, and more than one channel or a named one.
		bool ShouldShowNames() const;

		EVisibility GetLabelVisibility() const;

		// Room around the grid for the ruler's end labels, which center on their hashes and overhang the bar ends by half a
		// label, unless a readout or name row (or column) already sits at that end.
		FMargin GetContentPadding() const;

		// Room beside the bar the readout may spill into when it is wider than the bar: the ruler's cell, with a single
		// channel only; with several, each column is as wide as its readout.
		FMargin GetReadoutOverflowRoom() const;

		// Whole-widget background layer, hit-test invisible.
		TSharedPtr<SAudioToolkitFillWidget> BackgroundFill;

		TSharedPtr<SAudioToolkitRulerWidget> Ruler;
		TSharedPtr<STextBlock> TitleText;

		// One entry per channel, in channel order.
		TArray<FChannelWidgets> Channels;

		TSharedPtr<TAudioToolkitValueProvider<float>> ValueProvider;

		FAudioToolkitMeterWidgetSettings Settings;
		FAudioToolkitMeterWidgetSettings ResetSettings;
		FAudioToolkitValueControlBehaviorSettingsSlate BehaviorSettings;
		FAudioToolkitValueMapper Mapper;

		// Bar fill brushes overriding Settings.Bar.Brush for the first channels.
		TArray<FSlateBrush> ChannelBarBrushes;

		TFunction<TSharedRef<IAudioToolkitProceduralFill>()> ProceduralFillFactory;
		bool bAnimatedFill = false;
		bool bEnableOptionsMenu = false;

		TArray<FText> ChannelNames;

		// Layout inputs the current ChildSlot arrangement was built for; unset until the first build.
		TOptional<FLayoutKey> BuiltLayout;

		// The only value state (bar starts, levels and peaks per channel, one clipping level): settings and mapping changes
		// re-derive the display from it.
		TArray<float> NormalizedValueStarts;
		TArray<float> NormalizedValues;
		TArray<float> NormalizedPeaks;
		float NormalizedClipping = 1.0f;

		// Empty until the first publish, so the first derived positions always reach the provider and OnBarPositionsChanged.
		TArray<float> PublishedBarPositions;

		FOnAudioToolkitMeterValueCommitted OnValueCommitted;
		FOnAudioToolkitMeterBarPositionsChanged OnBarPositionsChanged;
		FOnAudioToolkitMeterSettingsChanged OnSettingsChanged;
	};
}

#undef UE_API
