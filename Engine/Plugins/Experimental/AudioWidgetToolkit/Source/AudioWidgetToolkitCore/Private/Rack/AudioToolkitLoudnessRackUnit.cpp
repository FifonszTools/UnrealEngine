// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DataProviders/AudioToolkitLoudnessProvider.h"
#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "DataSources/AudioToolkitLoudnessValues.h"
#include "Interfaces/IAudioDataRangeProvider.h"
#include "Interfaces/IAudioDataValueProvider.h"
#include "Misc/AssertionMacros.h"
#include "Rack/AudioToolkitAnalyzerRackBuiltInUnits.h"
#include "Rack/AudioToolkitAnalyzerRackUnit.h"
#include "Settings/AudioToolkitLoudnessMeterPanelWidgetSettings.h"
#include "Widgets/SAudioToolkitLoudnessMeterPanelWidget.h"

#define LOCTEXT_NAMESPACE "AudioToolkitLoudnessRackUnit"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitLoudnessRackUnitPrivate
	{
		FAudioToolkitAnalyzerRackAcceptedData MakeLoudnessValuesData()
		{
			return FAudioToolkitAnalyzerRackAcceptedData::Make<FAudioToolkitLoudnessValues>(EAudioDataProviderKind::Value);
		}

		FAudioToolkitAnalyzerRackAcceptedData MakeSamplesData()
		{
			return FAudioToolkitAnalyzerRackAcceptedData::Make<FAudioToolkitFixedSampledSequenceView>(EAudioDataProviderKind::Range);
		}

		// The loudness meter panel, fed ready loudness values from the host or its own analysis of the host's samples.
		class FLoudnessRackUnit final : public IAudioToolkitAnalyzerRackUnit
		{
		public:
			explicit FLoudnessRackUnit(const FAudioToolkitAnalyzerRackUnitParams& InParams)
			{
				using namespace AnalyzerRackUnitSettingsUtils;

				// Callers of MakeUnit may skip FindAcceptedProvider, so the provider is checked in full before the cast.
				const bool bComputesLoudness = MakeSamplesData().Matches(*InParams.Provider);

				if (bComputesLoudness)
				{
					SamplesProvider = StaticCastSharedRef<IAudioDataRangeProvider<FAudioToolkitFixedSampledSequenceView>>(InParams.Provider);
					LoudnessProvider = MakeShared<FAudioToolkitLoudnessProvider>();
				}
				else
				{
					checkf(MakeLoudnessValuesData().Matches(*InParams.Provider), TEXT("Loudness rack unit given provider '%s', which its unit type does not accept."), *InParams.Provider->GetDataTypeId().ToString());
					ValuesProvider = StaticCastSharedRef<IAudioDataValueProvider<FAudioToolkitLoudnessValues>>(InParams.Provider);
				}

				// The panel shows its reset button only while the reset is bound.
				const FSimpleDelegate OnResetAnalysis = bComputesLoudness ? FSimpleDelegate::CreateSP(LoudnessProvider.ToSharedRef(), &FAudioToolkitLoudnessProvider::Reset) : InParams.OnResetHostAnalysis;

				Panel = SNew(SAudioToolkitLoudnessMeterPanelWidget)
					.Settings(ImportSettingsText(InParams.SettingsText, MakeDefaultSettings()))
					.OnResetAnalysis(OnResetAnalysis)
					.OnSettingsChanged_Lambda([OnSettingsChanged = InParams.OnSettingsChanged](const FAudioToolkitLoudnessMeterPanelWidgetSettings& InSettings)
					{
						OnSettingsChanged.ExecuteIfBound();
					});

				if (bComputesLoudness)
				{
					LoudnessProvider->AddReceiver(Panel.ToSharedRef());
					SamplesProvider->AddStreamReceiver(LoudnessProvider.ToSharedRef());
				}
				else
				{
					ValuesProvider->AddReceiver(Panel.ToSharedRef());

					// The unit opens on the host's latest values, as no delivery follows while the host is paused.
					Panel->SetData(ValuesProvider->GetLatestData());
				}
			}

			virtual ~FLoudnessRackUnit() override
			{
				if (SamplesProvider.IsValid())
				{
					SamplesProvider->RemoveReceiver(LoudnessProvider.ToSharedRef());
				}
				else if (ValuesProvider.IsValid())
				{
					ValuesProvider->RemoveReceiver(Panel.ToSharedRef());
				}
			}

			// IAudioToolkitAnalyzerRackUnit interface overrides
			virtual TSharedRef<SWidget> GetWidget() const override
			{
				return Panel.ToSharedRef();
			}

			virtual FString GetSettingsText() const override
			{
				using namespace AnalyzerRackUnitSettingsUtils;

				return ExportSettingsText(Panel->GetSettings(), MakeDefaultSettings());
			}

		private:
			// The options menu opens from the header's cog, as in the Audio Insights loudness meter.
			static FAudioToolkitLoudnessMeterPanelWidgetSettings MakeDefaultSettings()
			{
				FAudioToolkitLoudnessMeterPanelWidgetSettings Settings;
				Settings.OptionsMenu = EAudioToolkitLoudnessMeterOptionsMenu::SettingsButton;

				return Settings;
			}

			TSharedPtr<SAudioToolkitLoudnessMeterPanelWidget> Panel;

			// Set when the host delivers ready loudness values.
			TSharedPtr<IAudioDataValueProvider<FAudioToolkitLoudnessValues>> ValuesProvider;

			// Set when the unit measures the loudness of the host's samples itself.
			TSharedPtr<IAudioDataRangeProvider<FAudioToolkitFixedSampledSequenceView>> SamplesProvider;
			TSharedPtr<FAudioToolkitLoudnessProvider> LoudnessProvider;
		};
	}

	FAudioToolkitAnalyzerRackUnitType AnalyzerRackBuiltInUnits::MakeLoudnessUnitType()
	{
		using namespace AudioToolkitLoudnessRackUnitPrivate;

		return FAudioToolkitAnalyzerRackUnitType{
			.Name            = "AudioWidgetToolkit.Loudness",
			.DisplayName     = LOCTEXT("LoudnessDisplayName", "Loudness"),
			.AcceptedData    = { MakeLoudnessValuesData(), MakeSamplesData() },
			.SizeCoefficient = 0.5f,
			.MakeUnit        = [](const FAudioToolkitAnalyzerRackUnitParams& InParams) -> TSharedRef<IAudioToolkitAnalyzerRackUnit>
			{
				return MakeShared<FLoudnessRackUnit>(InParams);
			} };
	}
}

#undef LOCTEXT_NAMESPACE
