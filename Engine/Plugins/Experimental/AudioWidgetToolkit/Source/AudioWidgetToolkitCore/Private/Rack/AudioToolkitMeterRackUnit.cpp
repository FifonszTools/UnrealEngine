// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "DataProviders/AudioToolkitSamplesToEnvelopeProvider.h"
#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "DataSources/AudioToolkitMeterChannelLevels.h"
#include "Interfaces/IAudioDataRangeProvider.h"
#include "Interfaces/IAudioDataReceiver.h"
#include "Interfaces/IAudioDataValueProvider.h"
#include "Misc/AssertionMacros.h"
#include "Rack/AudioToolkitAnalyzerRackBuiltInUnits.h"
#include "Rack/AudioToolkitAnalyzerRackUnit.h"
#include "Settings/AudioToolkitFillPainterSettings.h"
#include "Settings/AudioToolkitMeterChannel.h"
#include "Settings/AudioToolkitMeterEnvelopeSettings.h"
#include "Settings/AudioToolkitMeterWidgetSettings.h"
#include "Styling/StyleDefaults.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SAudioToolkitMeterWidget.h"

#define LOCTEXT_NAMESPACE "AudioToolkitMeterRackUnit"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitMeterRackUnitPrivate
	{
		FAudioToolkitAnalyzerRackAcceptedData MakeLevelsData()
		{
			return FAudioToolkitAnalyzerRackAcceptedData::Make<FAudioToolkitMeterChannelLevels>(EAudioDataProviderKind::Value);
		}

		FAudioToolkitAnalyzerRackAcceptedData MakeSamplesData()
		{
			return FAudioToolkitAnalyzerRackAcceptedData::Make<FAudioToolkitFixedSampledSequenceView>(EAudioDataProviderKind::Range);
		}

		// Passes the levels on to the meter, first giving it one bar per delivered channel.
		// An empty delivery (a reset) keeps the bars.
		class FMeterLevelsReceiver final : public IAudioDataReceiver<FAudioToolkitMeterChannelLevels>
		{
		public:
			explicit FMeterLevelsReceiver(const TSharedRef<SAudioToolkitMeterWidget>& InMeter)
				: Meter(InMeter)
			{
			}

			// IAudioDataReceiver interface overrides
			virtual void SetData(const FAudioToolkitMeterChannelLevels& InData) override
			{
				const TSharedPtr<SAudioToolkitMeterWidget> PinnedMeter = Meter.Pin();

				if (!PinnedMeter.IsValid())
				{
					return;
				}

				const int32 NumDeliveredChannels = InData.Levels.Num();

				if (NumDeliveredChannels > 0 && NumDeliveredChannels != PinnedMeter->GetNumChannels())
				{
					TArray<FAudioToolkitMeterChannel> Channels;
					Channels.SetNum(NumDeliveredChannels);

					PinnedMeter->SetChannels(Channels);
				}

				PinnedMeter->SetData(InData);
			}

		private:
			TWeakPtr<SAudioToolkitMeterWidget> Meter;
		};

		// The multi-channel meter with its options menu, fed ready levels from the host or its own RMS envelope of the host's samples.
		class FMeterRackUnit final : public IAudioToolkitAnalyzerRackUnit
		{
		public:
			explicit FMeterRackUnit(const FAudioToolkitAnalyzerRackUnitParams& InParams)
			{
				using namespace AnalyzerRackUnitSettingsUtils;

				Meter = SNew(SAudioToolkitMeterWidget)
					.Settings(ImportSettingsText(InParams.SettingsText, MakeDefaultSettings()))
					.EnableOptionsMenu(true)
					.OnSettingsChanged_Lambda([OnSettingsChanged = InParams.OnSettingsChanged](const FAudioToolkitMeterWidgetSettings& InSettings)
					{
						OnSettingsChanged.ExecuteIfBound();
					});

				// The menu's reset buttons go back to this unit's look, the one its saved settings are stored against.
				Meter->SetResetSettings(MakeDefaultSettings());

				// The bars keep their own width, centered in the tab, rather than stretching across it.
				Container = SNew(SBox)
					.HAlign(HAlign_Center)
					[
						Meter.ToSharedRef()
					];

				LevelsReceiver = MakeShared<FMeterLevelsReceiver>(Meter.ToSharedRef());

				// Callers of MakeUnit may skip FindAcceptedProvider, so the provider is checked in full before the cast.
				if (MakeSamplesData().Matches(*InParams.Provider))
				{
					SamplesProvider = StaticCastSharedRef<IAudioDataRangeProvider<FAudioToolkitFixedSampledSequenceView>>(InParams.Provider);
					EnvelopeProvider = MakeShared<FAudioToolkitSamplesToEnvelopeProvider>();
					EnvelopeProvider->SetChannelMode(EAudioToolkitEnvelopeChannelMode::PerChannel);
					EnvelopeProvider->SetEnvelopeSettings(MakeEnvelopeSettings());

					EnvelopeProvider->AddReceiver(LevelsReceiver.ToSharedRef());
					SamplesProvider->AddRangeReceiver(EnvelopeProvider.ToSharedRef(), EnvelopeProvider->GetViewRequest());
				}
				else
				{
					checkf(MakeLevelsData().Matches(*InParams.Provider), TEXT("Meter rack unit given provider '%s', which its unit type does not accept."), *InParams.Provider->GetDataTypeId().ToString());
					LevelsProvider = StaticCastSharedRef<IAudioDataValueProvider<FAudioToolkitMeterChannelLevels>>(InParams.Provider);

					LevelsProvider->AddReceiver(LevelsReceiver.ToSharedRef());

					// The unit opens on the host's latest levels, as no delivery follows while the host is paused.
					LevelsReceiver->SetData(LevelsProvider->GetLatestData());
				}
			}

			virtual ~FMeterRackUnit() override
			{
				if (SamplesProvider.IsValid())
				{
					SamplesProvider->RemoveReceiver(EnvelopeProvider.ToSharedRef());
				}
				else if (LevelsProvider.IsValid())
				{
					LevelsProvider->RemoveReceiver(LevelsReceiver.ToSharedRef());
				}
			}

			// IAudioToolkitAnalyzerRackUnit interface overrides
			virtual TSharedRef<SWidget> GetWidget() const override
			{
				return Container.ToSharedRef();
			}

			virtual FString GetSettingsText() const override
			{
				using namespace AnalyzerRackUnitSettingsUtils;

				return ExportSettingsText(Meter->GetSettings(), MakeDefaultSettings());
			}

		private:
			// The legacy rack meter's look: green bars with peak lines, without readouts or channel names.
			// The -60 to 0 dB scale is marked every 6 dB, and its curve gives the quiet levels room.
			static FAudioToolkitMeterWidgetSettings MakeDefaultSettings()
			{
				FAudioToolkitMeterWidgetSettings Settings;
				Settings.BarBackground = FAudioToolkitFillPainterSettings(FLinearColor(0.031f, 0.031f, 0.031f, 1.0f));
				Settings.Bar = FAudioToolkitFillPainterSettings(FLinearColor(0.025719f, 0.208333f, 0.069907f, 1.0f));
				Settings.bShowPeak = true;
				Settings.PeakColor = FLinearColor(0.24349f, 0.708333f, 0.357002f, 1.0f);
				Settings.Ruler.Step = 6.0f;
				Settings.Ruler.HashColor = FLinearColor(0.017642f, 0.017642f, 0.017642f, 1.0f);
				Settings.Ruler.LabelColor = FLinearColor(0.442708f, 0.442708f, 0.442708f, 1.0f);
				Settings.Ruler.LabelFont = FStyleDefaults::GetFontInfo(5);
				Settings.DesiredSize.X = 25.0;
				Settings.bShowChannelNames = false;
				Settings.ChannelSpacing = 5.0f;
				Settings.Behavior.RangeStart = -60.0f;
				Settings.Behavior.RangeEnd = 0.0f;
				Settings.Behavior.CurveExponent = 3.0f;
				Settings.Behavior.bShowLabel = false;

				return Settings;
			}

			// The legacy rack meter's analysis: RMS with 300 ms attack and release, peaks held for 4 seconds.
			static FAudioToolkitMeterEnvelopeSettings MakeEnvelopeSettings()
			{
				FAudioToolkitMeterEnvelopeSettings Settings;
				Settings.Mode = EAudioToolkitMeterEnvelopeMode::RMS;
				Settings.AttackTimeMs = 300.0f;
				Settings.ReleaseTimeMs = 300.0f;
				Settings.PeakHoldTimeMs = 4000.0f;

				return Settings;
			}

			TSharedPtr<SAudioToolkitMeterWidget> Meter;
			TSharedPtr<SWidget> Container;
			TSharedPtr<FMeterLevelsReceiver> LevelsReceiver;

			// Set when the host delivers ready levels.
			TSharedPtr<IAudioDataValueProvider<FAudioToolkitMeterChannelLevels>> LevelsProvider;

			// Set when the unit measures the levels of the host's samples itself.
			TSharedPtr<IAudioDataRangeProvider<FAudioToolkitFixedSampledSequenceView>> SamplesProvider;
			TSharedPtr<FAudioToolkitSamplesToEnvelopeProvider> EnvelopeProvider;
		};
	}

	FAudioToolkitAnalyzerRackUnitType AnalyzerRackBuiltInUnits::MakeMeterUnitType()
	{
		using namespace AudioToolkitMeterRackUnitPrivate;

		return FAudioToolkitAnalyzerRackUnitType{
			.Name            = "AudioWidgetToolkit.Meter",
			.DisplayName     = LOCTEXT("MeterDisplayName", "Meter"),
			.AcceptedData    = { MakeLevelsData(), MakeSamplesData() },
			.SizeCoefficient = 0.3f,
			.MakeUnit        = [](const FAudioToolkitAnalyzerRackUnitParams& InParams) -> TSharedRef<IAudioToolkitAnalyzerRackUnit>
			{
				return MakeShared<FMeterRackUnit>(InParams);
			} };
	}
}

#undef LOCTEXT_NAMESPACE
