// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Interfaces/IAudioDataProviderHandle.h"
#include "Internationalization/Text.h"
#include "Misc/OutputDeviceNull.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Textures/SlateIcon.h"
#include "UObject/Class.h"
#include "UObject/NameTypes.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

class SWidget;

namespace UE::Audio::WidgetToolkit
{
	// One kind of data a rack unit can be fed: a data type and the provider interface that delivers it.
	struct FAudioToolkitAnalyzerRackAcceptedData
	{
		template <typename T>
		static FAudioToolkitAnalyzerRackAcceptedData Make(EAudioDataProviderKind InProviderKind)
		{
			return FAudioToolkitAnalyzerRackAcceptedData{
				.DataTypeId   = TAudioDataTypeId<T>::Get(),
				.ProviderKind = InProviderKind };
		}

		// Whether the provider delivers this data type through this provider kind, so it can be cast to that interface.
		bool Matches(const IAudioDataProviderHandle& InProvider) const
		{
			return InProvider.GetDataTypeId() == DataTypeId && InProvider.GetProviderKind() == ProviderKind;
		}

		FName DataTypeId;
		EAudioDataProviderKind ProviderKind = EAudioDataProviderKind::Value;
	};

	/**
	 * One analyzer in the rack: its widget and the analysis that feeds it.
	 * The rack builds a unit when its tab opens and destroys it when the tab closes.
	 * A unit attaches to its provider when built and detaches when destroyed; the host starts and stops its providers.
	 */
	class IAudioToolkitAnalyzerRackUnit
	{
	public:
		virtual ~IAudioToolkitAnalyzerRackUnit() = default;

		// The widget the unit's tab shows.
		virtual TSharedRef<SWidget> GetWidget() const = 0;

		// The unit's settings as text, for the host to save and hand back in FAudioToolkitAnalyzerRackUnitParams.
		virtual FString GetSettingsText() const = 0;
	};

	// What a unit is built from.
	struct FAudioToolkitAnalyzerRackUnitParams
	{
		// The host's provider that delivers the first data the unit type accepts.
		// Its data type id and kind guarantee the provider interface it can be cast to.
		TSharedRef<IAudioDataProviderHandle> Provider;

		// The settings the host saved for this unit type, as GetSettingsText wrote them; empty for the defaults.
		FString SettingsText;

		// To call once an edit of the unit's settings is done, so the rack has the host save them.
		FSimpleDelegate OnSettingsChanged;

		// The host's restart of the analysis behind a provider of ready results (loudness values); unbound when the host has none.
		FSimpleDelegate OnResetHostAnalysis;
	};

	// A kind of analyzer the rack can show.
	// A rack shows a unit type only when one of its host's providers delivers data the type accepts.
	struct FAudioToolkitAnalyzerRackUnitType
	{
		// The host provider that delivers the accepted data, trying the accepted data in order; null when none does.
		UE_API TSharedPtr<IAudioDataProviderHandle> FindAcceptedProvider(TConstArrayView<TSharedRef<IAudioDataProviderHandle>> InProviders) const;

		// Identifies the unit type, its saved settings and its tab in a saved layout.
		// Must not contain an underscore, which separates the unit type names in a rack's layout name.
		FName Name;

		FText DisplayName;
		FSlateIcon Icon;

		// The data the unit can be fed, most preferred first: a ready result (loudness values) before the samples behind it.
		TArray<FAudioToolkitAnalyzerRackAcceptedData> AcceptedData;

		// Whether the default layout opens the unit's tab.
		bool bOpenByDefault = true;

		// The unit's share of the rack's height in the default layout.
		float SizeCoefficient = 1.0f;

		TFunction<TSharedRef<IAudioToolkitAnalyzerRackUnit>(const FAudioToolkitAnalyzerRackUnitParams&)> MakeUnit;
	};
}

// Settings text for IAudioToolkitAnalyzerRackUnit::GetSettingsText and FAudioToolkitAnalyzerRackUnitParams::SettingsText.
namespace UE::Audio::WidgetToolkit::AnalyzerRackUnitSettingsUtils
{
	// A unit's settings struct as text: only the fields that differ from the unit's defaults, and empty when none does.
	// A later change of a default then reaches the fields the user never edited.
	template <typename TSettings>
	FString ExportSettingsText(const TSettings& InSettings, const TSettings& InDefaults)
	{
		FString Text;
		TSettings::StaticStruct()->ExportText(Text, &InSettings, &InDefaults, nullptr, PPF_None, nullptr);

		// ExportText writes an empty field list when no field differs.
		if (Text == TEXT("()"))
		{
			Text.Reset();
		}

		return Text;
	}

	// The settings ExportSettingsText wrote over the same defaults; the defaults when the text is empty or cannot be read.
	template <typename TSettings>
	TSettings ImportSettingsText(const FString& InText, const TSettings& InDefaults)
	{
		if (InText.IsEmpty())
		{
			return InDefaults;
		}

		// Unreadable text is expected from an older or edited save, so its errors are not reported.
		FOutputDeviceNull IgnoredErrors;
		TSettings Imported = InDefaults;
		const TCHAR* const ImportEnd = TSettings::StaticStruct()->ImportText(*InText, &Imported, nullptr, PPF_None, &IgnoredErrors, TSettings::StaticStruct()->GetName());

		return ImportEnd ? Imported : InDefaults;
	}
}

#undef UE_API
