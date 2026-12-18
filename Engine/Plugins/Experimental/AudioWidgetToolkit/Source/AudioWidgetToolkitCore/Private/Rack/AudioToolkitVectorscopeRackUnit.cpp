// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "Interfaces/IAudioDataRangeProvider.h"
#include "Misc/AssertionMacros.h"
#include "Rack/AudioToolkitAnalyzerRackBuiltInUnits.h"
#include "Rack/AudioToolkitAnalyzerRackUnit.h"
#include "Settings/AudioToolkitVectorscopePanelWidgetSettings.h"
#include "Widgets/SAudioToolkitVectorscopePanelWidget.h"

#define LOCTEXT_NAMESPACE "AudioToolkitVectorscopeRackUnit"

namespace UE::Audio::WidgetToolkit
{
	namespace AudioToolkitVectorscopeRackUnitPrivate
	{
		FAudioToolkitAnalyzerRackAcceptedData MakeSamplesData()
		{
			return FAudioToolkitAnalyzerRackAcceptedData::Make<FAudioToolkitFixedSampledSequenceView>(EAudioDataProviderKind::Range);
		}

		// The vectorscope panel, reading its persistence window from the host's samples.
		class FVectorscopeRackUnit final : public IAudioToolkitAnalyzerRackUnit
		{
		public:
			explicit FVectorscopeRackUnit(const FAudioToolkitAnalyzerRackUnitParams& InParams)
			{
				using namespace AnalyzerRackUnitSettingsUtils;

				Panel = SNew(SAudioToolkitVectorscopePanelWidget)
					.OnSettingsChanged_Lambda([OnSettingsChanged = InParams.OnSettingsChanged](const FAudioToolkitVectorscopePanelWidgetSettings& InSettings)
					{
						OnSettingsChanged.ExecuteIfBound();
					});

				Panel->SetSettings(ImportSettingsText(InParams.SettingsText, MakeDefaultSettings()));
				Panel->SetResetSettings(MakeDefaultSettings());

				checkf(MakeSamplesData().Matches(*InParams.Provider), TEXT("Vectorscope rack unit given provider '%s', which its unit type does not accept."), *InParams.Provider->GetDataTypeId().ToString());
				SamplesProvider = StaticCastSharedRef<IAudioDataRangeProvider<FAudioToolkitFixedSampledSequenceView>>(InParams.Provider);
				SamplesProvider->AddRangeReceiver(Panel.ToSharedRef(), Panel->GetViewRequest());
			}

			virtual ~FVectorscopeRackUnit() override
			{
				SamplesProvider->RemoveReceiver(Panel.ToSharedRef());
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
			// The legacy rack vectorscope's look: a green trace over 30 ms on a near-black background with a faint grid.
			static FAudioToolkitVectorscopePanelWidgetSettings MakeDefaultSettings()
			{
				FAudioToolkitVectorscopePanelWidgetSettings Settings;
				Settings.BackgroundSettings.FillPainterSettings.Color = FLinearColor(0.00273f, 0.00478f, 0.00368f, 1.0f);
				Settings.GridSettings.GridColor = FSlateColor(FLinearColor(0.05f, 0.05f, 0.05f, 0.5f));
				Settings.GridSettings.GridThickness = 1.0f;
				Settings.ViewerSettings.LineColor = FSlateColor(FLinearColor(0.0075f, 0.57758f, 0.05448f, 1.0f));
				Settings.ViewerSettings.LineThickness = 2.5f;
				Settings.PersistenceMs = 30.0f;

				return Settings;
			}

			TSharedPtr<SAudioToolkitVectorscopePanelWidget> Panel;
			TSharedPtr<IAudioDataRangeProvider<FAudioToolkitFixedSampledSequenceView>> SamplesProvider;
		};
	}

	FAudioToolkitAnalyzerRackUnitType AnalyzerRackBuiltInUnits::MakeVectorscopeUnitType()
	{
		using namespace AudioToolkitVectorscopeRackUnitPrivate;

		return FAudioToolkitAnalyzerRackUnitType{
			.Name            = "AudioWidgetToolkit.Vectorscope",
			.DisplayName     = LOCTEXT("VectorscopeDisplayName", "Vectorscope"),
			.AcceptedData    = { MakeSamplesData() },
			.SizeCoefficient = 0.2f,
			.MakeUnit        = [](const FAudioToolkitAnalyzerRackUnitParams& InParams) -> TSharedRef<IAudioToolkitAnalyzerRackUnit>
			{
				return MakeShared<FVectorscopeRackUnit>(InParams);
			} };
	}
}

#undef LOCTEXT_NAMESPACE
