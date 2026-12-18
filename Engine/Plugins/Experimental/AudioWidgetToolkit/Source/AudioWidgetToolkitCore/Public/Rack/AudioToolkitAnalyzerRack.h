// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Framework/Docking/TabManager.h"
#include "Internationalization/Text.h"
#include "Rack/AudioToolkitAnalyzerRackUnit.h"
#include "Settings/AudioToolkitAnalyzerRackSettings.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

class SBox;
class SDockTab;
class SWidget;

namespace UE::Audio::WidgetToolkit
{
	// Fired with the rack's settings after a layout change or a unit's settings edit, so the host can save them.
	// Also fired when the host tab closes, and when the rack is closed, rebuilt or destroyed with its tabs open.
	// The binding must stay callable as long as the rack lives.
	// An owner bound with CreateSP can no longer be called from the rack's destructor, so it calls Close before releasing the rack.
	DECLARE_DELEGATE_OneParam(FOnAudioToolkitAnalyzerRackSettingsChanged, const FAudioToolkitAnalyzerRackSettings& /*InSettings*/);

	// What a rack is built from.
	struct FAudioToolkitAnalyzerRackParams
	{
		// The host's data providers, which the host starts and stops (a samples provider's sample source too).
		// A unit type shows only when one of them delivers data it accepts.
		// They must deliver on the game thread: the units register with them inline and update their widgets from SetData.
		// Set their source display names before building the rack: its toolbar shows them.
		TArray<TSharedRef<IAudioDataProviderHandle>> Providers;

		// Names the host's saved layout; the names of the unit types the providers feed are appended to it.
		FName LayoutName;

		// What the host saved from an earlier rack.
		FAudioToolkitAnalyzerRackSettings Settings;

		FOnAudioToolkitAnalyzerRackSettingsChanged OnSettingsChanged;

		// Restarts the analysis behind a provider of ready results, for a unit's reset (the loudness timer's).
		// A unit fed ready results offers no reset while this is unbound.
		FSimpleDelegate OnResetAnalysis;
	};

	namespace AnalyzerRackUtils
	{
		// The base name followed by the unit type names in name order.
		// Hosts that feed different units never share a layout, and a newly registered unit type gets a fresh default layout.
		UE_API FName MakeLayoutName(FName InBaseName, TConstArrayView<FName> InUnitTypeNames);

		// The saved layout when it can be read, has a primary area and carries the default layout's name.
		// The default layout otherwise.
		UE_API TSharedRef<FTabManager::FLayout> LoadLayout(const FString& InSavedLayout, const TSharedRef<FTabManager::FLayout>& InDefaultLayout);

		// The providers' source display names in provider order, without empty names and repeats.
		UE_API TArray<FText> GetDistinctSourceDisplayNames(TConstArrayView<TSharedRef<IAudioDataProviderHandle>> InProviders);
	}

	/**
	 * Shows the analyzer units its host's providers can feed as docking tabs, with a menu that shows and hides them.
	 * The unit types come from FAudioToolkitAnalyzerRackUnitRegistry when the rack is built.
	 * A unit is built when its tab opens and destroyed when the tab closes.
	 * The host saves the layout and the units' settings (FAudioToolkitAnalyzerRackSettings) and hands them back to the next rack.
	 * Build one with MakeShared; game thread only.
	 */
	class FAudioToolkitAnalyzerRack : public TSharedFromThis<FAudioToolkitAnalyzerRack>
	{
	public:
		UE_API explicit FAudioToolkitAnalyzerRack(const FAudioToolkitAnalyzerRackParams& InParams);
		UE_API ~FAudioToolkitAnalyzerRack();

		// Builds the rack inside the host's dock tab, replacing a rack built by an earlier call.
		// Takes over the dock tab's OnTabClosed, so the units' tabs close with it; the host must not bind it, before or after.
		UE_API TSharedRef<SWidget> CreateWidget(const TSharedRef<SDockTab>& InDockTab, const FSpawnTabArgs& InSpawnTabArgs);

		// Saves the layout and the units' settings through OnSettingsChanged, then removes the unit tabs until CreateWidget builds them again.
		UE_API void Close();

		// The current layout and the settings of every unit that has reported an edit or was handed over saved.
		UE_API const FAudioToolkitAnalyzerRackSettings& GetSettings() const;

	private:
		// A registered unit type that one of the host's providers feeds.
		struct FFedUnitType
		{
			FAudioToolkitAnalyzerRackUnitType Type;
			TSharedRef<IAudioDataProviderHandle> Provider;
		};

		// One stack per fed unit type, top to bottom in registration order.
		TSharedRef<FTabManager::FLayout> MakeDefaultLayout() const;

		TSharedRef<SDockTab> SpawnUnitTab(const FSpawnTabArgs& InArgs, int32 InFedUnitTypeIndex);
		TSharedRef<SWidget> MakeUnitsMenu();
		void ToggleUnitTab(FName InUnitTypeName);
		bool IsUnitTabOpen(FName InUnitTypeName) const;

		void HandleUnitTabClosed(TSharedRef<SDockTab> InTab, FName InUnitTypeName);
		void HandleUnitSettingsChanged(FName InUnitTypeName);
		void HandlePersistLayout(const TSharedRef<FTabManager::FLayout>& InLayout);
		void HandleHostTabClosed(TSharedRef<SDockTab> InTab);

		// Stores the unit's current settings, which can hold an edit it has not reported yet; returns whether they changed.
		bool StoreUnitSettings(FName InUnitTypeName, const IAudioToolkitAnalyzerRackUnit& InUnit);

		// Saves the current layout while the unit tabs are up, then closes the tabs without saving the layout they leave.
		// Forgets the spawners and the host tab's OnTabClosed.
		// Removes the unit tab area from the host's widget, which can outlive the tab manager.
		void CloseTabManager();

		TArray<FFedUnitType> FedUnitTypes;
		FName LayoutName;

		// The fed providers' source display names: the toolbar shows them, and the units menu names each unit's when there are several.
		TArray<FText> SourceDisplayNames;

		FAudioToolkitAnalyzerRackSettings Settings;
		FOnAudioToolkitAnalyzerRackSettingsChanged OnSettingsChanged;
		FSimpleDelegate OnResetAnalysis;

		TSharedPtr<FTabManager> TabManager;

		// The dock tab whose OnTabClosed the rack took over.
		TWeakPtr<SDockTab> HostTab;

		// The box holding the restored unit tab area, which the host's widget keeps alive.
		TWeakPtr<SBox> UnitTabsBox;

		// The units whose tabs are open, by unit type name.
		TMap<FName, TSharedRef<IAudioToolkitAnalyzerRackUnit>> OpenUnits;
	};
}

#undef UE_API
