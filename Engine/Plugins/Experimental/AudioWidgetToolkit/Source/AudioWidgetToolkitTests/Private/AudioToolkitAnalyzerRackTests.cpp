// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Algo/Find.h"
#include "DataProviders/AudioDataProviderBase.h"
#include "DataSources/AudioToolkitFixedSampledSequenceView.h"
#include "DataSources/AudioToolkitLoudnessValues.h"
#include "DataSources/AudioToolkitMeterChannelLevels.h"
#include "Framework/Docking/TabManager.h"
#include "Interfaces/IAudioDataProviderHandle.h"
#include "Layout/Children.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Rack/AudioToolkitAnalyzerRack.h"
#include "Rack/AudioToolkitAnalyzerRackUnit.h"
#include "Rack/AudioToolkitAnalyzerRackUnitRegistry.h"
#include "Settings/AudioToolkitLoudnessMeterPanelWidgetSettings.h"
#include "Settings/AudioToolkitMeterWidgetSettings.h"
#include "Templates/SharedPointer.h"
#include "UObject/Class.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SAudioToolkitLoudnessMeterPanelWidget.h"
#include "Widgets/SAudioToolkitMeterWidget.h"
#include "Widgets/SNullWidget.h"

#if WITH_DEV_AUTOMATION_TESTS

#define AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS (EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

namespace AudioToolkitAnalyzerRackTestsPrivate
{
	using namespace UE::Audio::WidgetToolkit;

	// A provider that only reports what it delivers; matching never starts or reads it.
	class FTestProviderHandle final : public IAudioDataProviderHandle
	{
	public:
		FTestProviderHandle(FName InDataTypeId, EAudioDataProviderKind InProviderKind, const FText& InSourceDisplayName = FText::GetEmpty())
			: DataTypeId(InDataTypeId)
			, ProviderKind(InProviderKind)
			, SourceDisplayName(InSourceDisplayName)
		{
		}

		// IAudioDataProviderHandle interface overrides
		virtual FName GetDataTypeId() const override
		{
			return DataTypeId;
		}

		virtual EAudioDataProviderKind GetProviderKind() const override
		{
			return ProviderKind;
		}

		virtual FText GetSourceDisplayName() const override
		{
			return SourceDisplayName;
		}

		virtual void Start() override
		{
		}

		virtual void Stop() override
		{
		}

	private:
		FName DataTypeId;
		EAudioDataProviderKind ProviderKind = EAudioDataProviderKind::Value;
		FText SourceDisplayName;
	};

	// A value provider a test delivers to by hand, like a host's provider of ready results.
	template <typename T>
	class TTestValueProvider final : public TAudioDataValueProviderBase<T>
	{
	public:
		void Deliver(const T& InData)
		{
			LatestData = InData;

			this->ForEachLiveReceiver([this, &InData](IAudioDataReceiver<T>& InReceiver, const TAudioDataReceiverEntry<T>& InEntry)
			{
				this->DeliverToReceiver(InReceiver, InEntry, InData);
			});
		}

		// IAudioDataProviderHandle interface overrides
		virtual void Start() override
		{
		}

		virtual void Stop() override
		{
		}

		// IAudioDataValueProvider interface overrides
		virtual const T& GetLatestData() const override
		{
			return LatestData;
		}

	private:
		T LatestData{};
	};

	template <typename T>
	TSharedRef<IAudioDataProviderHandle> MakeTestProvider(EAudioDataProviderKind InProviderKind)
	{
		return MakeShared<FTestProviderHandle>(TAudioDataTypeId<T>::Get(), InProviderKind);
	}

	const FAudioToolkitAnalyzerRackUnitType* FindRegisteredUnitType(FName InName)
	{
		return Algo::FindByPredicate(FAudioToolkitAnalyzerRackUnitRegistry::Get().GetUnitTypes(), [InName](const FAudioToolkitAnalyzerRackUnitType& InUnitType)
		{
			return InUnitType.Name == InName;
		});
	}

	// The built-in unit types a rack with these providers shows, in registration order.
	TArray<FName> GetFedBuiltInUnitTypeNames(TConstArrayView<TSharedRef<IAudioDataProviderHandle>> InProviders)
	{
		const FName BuiltInUnitTypeNames[] = { "AudioWidgetToolkit.Loudness", "AudioWidgetToolkit.Meter", "AudioWidgetToolkit.Vectorscope" };

		TArray<FName> FedNames;

		for (const FAudioToolkitAnalyzerRackUnitType& UnitType : FAudioToolkitAnalyzerRackUnitRegistry::Get().GetUnitTypes())
		{
			const bool bBuiltIn = Algo::Find(BuiltInUnitTypeNames, UnitType.Name) != nullptr;

			if (bBuiltIn && UnitType.FindAcceptedProvider(InProviders).IsValid())
			{
				FedNames.Add(UnitType.Name);
			}
		}

		return FedNames;
	}

	// Settings text with the given fields set, over the struct defaults; a unit reads it over its own defaults.
	template <typename TSettings>
	FString ExportOverStructDefaults(const TSettings& InSettings)
	{
		const TSettings Defaults;
		FString Text;
		TSettings::StaticStruct()->ExportText(Text, &InSettings, &Defaults, nullptr, PPF_None, nullptr);

		return Text;
	}

	// The meter unit's widget centers the meter in a box.
	TSharedRef<SAudioToolkitMeterWidget> GetMeterOfMeterUnit(const IAudioToolkitAnalyzerRackUnit& InUnit)
	{
		return StaticCastSharedRef<SAudioToolkitMeterWidget>(InUnit.GetWidget()->GetChildren()->GetChildAt(0));
	}

	// A unit without a panel: it keeps the settings text it was built with until a stand-in edit changes it.
	class FTestRackUnit final : public IAudioToolkitAnalyzerRackUnit
	{
	public:
		explicit FTestRackUnit(const FAudioToolkitAnalyzerRackUnitParams& InParams)
			: SettingsText(InParams.SettingsText)
			, OnSettingsChanged(InParams.OnSettingsChanged)
		{
		}

		// Stands in for an edit made in the unit's widget.
		void EditSettings(const FString& InSettingsText)
		{
			SettingsText = InSettingsText;

			OnSettingsChanged.ExecuteIfBound();
		}

		// Stands in for an edit the unit reports only once it is done, like one made in a color picker left open.
		void EditSettingsUnreported(const FString& InSettingsText)
		{
			SettingsText = InSettingsText;
		}

		// IAudioToolkitAnalyzerRackUnit interface overrides
		virtual TSharedRef<SWidget> GetWidget() const override
		{
			return SNullWidget::NullWidget;
		}

		virtual FString GetSettingsText() const override
		{
			return SettingsText;
		}

	private:
		FString SettingsText;
		FSimpleDelegate OnSettingsChanged;
	};

	FAudioToolkitAnalyzerRackUnitType MakeTestUnitType(FName InName)
	{
		return FAudioToolkitAnalyzerRackUnitType{ .Name = InName };
	}

	// A default layout like the rack's: one stack holding one open tab.
	TSharedRef<FTabManager::FLayout> MakeTestLayout(FName InLayoutName, FName InTabName, float InSizeCoefficient)
	{
		return FTabManager::NewLayout(InLayoutName)
			->AddArea(
				FTabManager::NewPrimaryArea()
				->SetOrientation(Orient_Vertical)
				->Split(
					FTabManager::NewStack()
					->SetSizeCoefficient(InSizeCoefficient)
					->AddTab(InTabName, ETabState::OpenedTab)));
	}

	// The layout as FTabManager::PersistLayout saves it, with its primary area's index; a built layout has none.
	FString MakeSavedTestLayout(FName InLayoutName, FName InTabName, float InSizeCoefficient)
	{
		FString SavedLayout = MakeTestLayout(InLayoutName, InTabName, InSizeCoefficient)->ToString();
		SavedLayout.ReplaceInline(TEXT("\"PrimaryAreaIndex\": -1"), TEXT("\"PrimaryAreaIndex\": 0"));

		return SavedLayout;
	}

	// The widget, or its first descendant, of the type; matched by type name, as some Slate widget types are private.
	TSharedPtr<SWidget> FindWidgetOfType(const TSharedRef<SWidget>& InWidget, FName InTypeName)
	{
		if (InWidget->GetType() == InTypeName)
		{
			return InWidget;
		}

		FChildren* const Children = InWidget->GetChildren();

		for (int32 ChildIndex = 0; ChildIndex < Children->Num(); ++ChildIndex)
		{
			const TSharedPtr<SWidget> FoundWidget = FindWidgetOfType(Children->GetChildAt(ChildIndex), InTypeName);

			if (FoundWidget.IsValid())
			{
				return FoundWidget;
			}
		}

		return nullptr;
	}

	// Whether the widget holds a docking area, which reaches its tab manager when painted.
	// Matched by type name, as SDockingArea is private to Slate.
	bool HasDockingArea(const TSharedRef<SWidget>& InWidget)
	{
		static const FName DockingAreaTypeName("SDockingArea");

		return FindWidgetOfType(InWidget, DockingAreaTypeName).IsValid();
	}
}

// A unit type takes the provider of the first data it accepts, wherever that provider sits in the host's list.
// A provider of the right data type but the wrong kind does not match, and with no match the unit type is not shown.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackMatchingTest, "AudioWidgetToolkit.AnalyzerRack.Matching", AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS)
bool FAudioToolkitAnalyzerRackMatchingTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	// Like the loudness unit: ready loudness values first, samples to compute them from second.
	FAudioToolkitAnalyzerRackUnitType UnitType = MakeTestUnitType("Test.Loudness");
	UnitType.AcceptedData = {
		FAudioToolkitAnalyzerRackAcceptedData::Make<FAudioToolkitLoudnessValues>(EAudioDataProviderKind::Value),
		FAudioToolkitAnalyzerRackAcceptedData::Make<FAudioToolkitFixedSampledSequenceView>(EAudioDataProviderKind::Range) };

	const TSharedRef<IAudioDataProviderHandle> SamplesProvider = MakeTestProvider<FAudioToolkitFixedSampledSequenceView>(EAudioDataProviderKind::Range);
	const TSharedRef<IAudioDataProviderHandle> LoudnessProvider = MakeTestProvider<FAudioToolkitLoudnessValues>(EAudioDataProviderKind::Value);
	const TSharedRef<IAudioDataProviderHandle> LevelsProvider = MakeTestProvider<FAudioToolkitMeterChannelLevels>(EAudioDataProviderKind::Value);
	const TSharedRef<IAudioDataProviderHandle> LoudnessRangeProvider = MakeTestProvider<FAudioToolkitLoudnessValues>(EAudioDataProviderKind::Range);

	TestTrue(TEXT("Preferred data listed second"), UnitType.FindAcceptedProvider({ SamplesProvider, LoudnessProvider }) == LoudnessProvider);
	TestTrue(TEXT("Samples only"), UnitType.FindAcceptedProvider({ LevelsProvider, SamplesProvider }) == SamplesProvider);
	TestFalse(TEXT("No accepted data"), UnitType.FindAcceptedProvider({ LevelsProvider }).IsValid());
	TestFalse(TEXT("Data type with the wrong kind"), UnitType.FindAcceptedProvider({ LoudnessRangeProvider }).IsValid());
	TestFalse(TEXT("No providers"), UnitType.FindAcceptedProvider({}).IsValid());

	return true;
}

// The registry keeps unit types in registration order, the order of the default layout, and unregistering removes one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackRegistryTest, "AudioWidgetToolkit.AnalyzerRack.Registry", AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS)
bool FAudioToolkitAnalyzerRackRegistryTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	FAudioToolkitAnalyzerRackUnitRegistry Registry;
	const FAudioToolkitAnalyzerRackUnitTypeHandle HandleB = Registry.RegisterUnitType(MakeTestUnitType("Test.B"));
	const FAudioToolkitAnalyzerRackUnitTypeHandle HandleA = Registry.RegisterUnitType(MakeTestUnitType("Test.A"));
	const FAudioToolkitAnalyzerRackUnitTypeHandle HandleC = Registry.RegisterUnitType(MakeTestUnitType("Test.C"));
	TestTrue(TEXT("Registered Test.B"), HandleB.IsValid());
	TestTrue(TEXT("Registered Test.A"), HandleA.IsValid());
	TestTrue(TEXT("Registered Test.C"), HandleC.IsValid());

	if (TestEqual(TEXT("Registered count"), Registry.GetUnitTypes().Num(), 3))
	{
		TestEqual(TEXT("First"), Registry.GetUnitTypes()[0].Name, FName("Test.B"));
		TestEqual(TEXT("Second"), Registry.GetUnitTypes()[1].Name, FName("Test.A"));
		TestEqual(TEXT("Third"), Registry.GetUnitTypes()[2].Name, FName("Test.C"));
	}

	Registry.UnregisterUnitType(HandleA);

	if (TestEqual(TEXT("Count after unregistering"), Registry.GetUnitTypes().Num(), 2))
	{
		TestEqual(TEXT("First after unregistering"), Registry.GetUnitTypes()[0].Name, FName("Test.B"));
		TestEqual(TEXT("Second after unregistering"), Registry.GetUnitTypes()[1].Name, FName("Test.C"));
	}

	return true;
}

// Only the handle of the current registration removes a unit type; a stale or invalid handle removes nothing.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackRegistryHandleTest, "AudioWidgetToolkit.AnalyzerRack.RegistryHandle", AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS)
bool FAudioToolkitAnalyzerRackRegistryHandleTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	FAudioToolkitAnalyzerRackUnitRegistry Registry;
	const FAudioToolkitAnalyzerRackUnitTypeHandle StaleHandle = Registry.RegisterUnitType(MakeTestUnitType("Test.A"));
	Registry.UnregisterUnitType(StaleHandle);

	const FAudioToolkitAnalyzerRackUnitTypeHandle CurrentHandle = Registry.RegisterUnitType(MakeTestUnitType("Test.A"));

	if (!TestTrue(TEXT("Registered again"), CurrentHandle.IsValid()))
	{
		return false;
	}

	Registry.UnregisterUnitType(StaleHandle);
	TestEqual(TEXT("Stale handle keeps the new registration"), Registry.GetUnitTypes().Num(), 1);

	Registry.UnregisterUnitType(FAudioToolkitAnalyzerRackUnitTypeHandle());
	TestEqual(TEXT("Invalid handle keeps the registration"), Registry.GetUnitTypes().Num(), 1);

	Registry.UnregisterUnitType(CurrentHandle);
	TestEqual(TEXT("Current handle removes the registration"), Registry.GetUnitTypes().Num(), 0);

	return true;
}

// The layout name follows the fed unit types in name order, whatever order the rack finds them in.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackLayoutNameTest, "AudioWidgetToolkit.AnalyzerRack.LayoutName", AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS)
bool FAudioToolkitAnalyzerRackLayoutNameTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	TestEqual(TEXT("Two unit types"), AnalyzerRackUtils::MakeLayoutName("Host", { FName("Meter"), FName("Loudness") }), FName("Host_Loudness_Meter"));
	TestEqual(TEXT("No unit types"), AnalyzerRackUtils::MakeLayoutName("Host", {}), FName("Host"));

	return true;
}

// The rack's source display names come in provider order without empty names and repeats.
// A provider base names no source until the host sets one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackSourceDisplayNamesTest, "AudioWidgetToolkit.AnalyzerRack.SourceDisplayNames", AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS)
bool FAudioToolkitAnalyzerRackSourceDisplayNamesTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	const FText MasterSubmix = INVTEXT("Master Submix");
	const FText MusicBus = INVTEXT("Music Bus");
	const FName LevelsId = TAudioDataTypeId<FAudioToolkitMeterChannelLevels>::Get();

	const TSharedRef<IAudioDataProviderHandle> MusicProvider = MakeShared<FTestProviderHandle>(LevelsId, EAudioDataProviderKind::Value, MusicBus);
	const TSharedRef<IAudioDataProviderHandle> UnnamedProvider = MakeShared<FTestProviderHandle>(LevelsId, EAudioDataProviderKind::Value);
	const TSharedRef<IAudioDataProviderHandle> MasterProvider = MakeShared<FTestProviderHandle>(LevelsId, EAudioDataProviderKind::Value, MasterSubmix);
	const TSharedRef<IAudioDataProviderHandle> SecondMusicProvider = MakeShared<FTestProviderHandle>(LevelsId, EAudioDataProviderKind::Value, MusicBus);

	const TArray<FText> Names = AnalyzerRackUtils::GetDistinctSourceDisplayNames({ MusicProvider, UnnamedProvider, MasterProvider, SecondMusicProvider });

	if (TestEqual(TEXT("Distinct names"), Names.Num(), 2))
	{
		TestTrue(TEXT("First name"), Names[0].EqualTo(MusicBus));
		TestTrue(TEXT("Second name"), Names[1].EqualTo(MasterSubmix));
	}

	TestEqual(TEXT("Unnamed providers only"), AnalyzerRackUtils::GetDistinctSourceDisplayNames({ UnnamedProvider }).Num(), 0);

	const TSharedRef<TTestValueProvider<FAudioToolkitMeterChannelLevels>> BaseProvider = MakeShared<TTestValueProvider<FAudioToolkitMeterChannelLevels>>();
	TestTrue(TEXT("Provider base names no source"), BaseProvider->GetSourceDisplayName().IsEmpty());

	BaseProvider->SetSourceDisplayName(MasterSubmix);
	TestTrue(TEXT("Provider base names the set source"), BaseProvider->GetSourceDisplayName().EqualTo(MasterSubmix));

	return true;
}

// A saved layout of the same rack comes back as saved.
// One that cannot be read, has no primary area, or belongs to a rack with other unit types, falls back to the default layout.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackLoadLayoutTest, "AudioWidgetToolkit.AnalyzerRack.LoadLayout", AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS)
bool FAudioToolkitAnalyzerRackLoadLayoutTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	const TSharedRef<FTabManager::FLayout> DefaultLayout = MakeTestLayout("Host_Meter", "Meter", 1.0f);
	const FString SavedLayout = MakeSavedTestLayout("Host_Meter", "Meter", 0.5f);
	const FString OtherUnitsLayout = MakeSavedTestLayout("Host_Loudness_Meter", "Meter", 0.5f);
	const FString FloatingOnlyLayout = FTabManager::NewLayout("Host_Meter")
		->AddArea(FTabManager::NewArea(400.0f, 300.0f)->Split(FTabManager::NewStack()->AddTab("Meter", ETabState::OpenedTab)))
		->ToString();

	TestEqual(TEXT("Saved layout"), AnalyzerRackUtils::LoadLayout(SavedLayout, DefaultLayout)->ToString(), SavedLayout);
	TestTrue(TEXT("No saved layout"), AnalyzerRackUtils::LoadLayout(FString(), DefaultLayout) == DefaultLayout);
	TestTrue(TEXT("Unreadable layout"), AnalyzerRackUtils::LoadLayout(TEXT("not a layout"), DefaultLayout) == DefaultLayout);
	TestTrue(TEXT("Layout of other unit types"), AnalyzerRackUtils::LoadLayout(OtherUnitsLayout, DefaultLayout) == DefaultLayout);
	TestTrue(TEXT("Layout without areas"), AnalyzerRackUtils::LoadLayout(FTabManager::NewLayout("Host_Meter")->ToString(), DefaultLayout) == DefaultLayout);
	TestTrue(TEXT("Layout without a primary area"), AnalyzerRackUtils::LoadLayout(FloatingOnlyLayout, DefaultLayout) == DefaultLayout);

	return true;
}

// Closing the host's tab saves the layout at once, and the next rack restores it over its own default.
// A tab the saved layout leaves closed stays closed although the unit type now opens by default.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackLayoutRoundTripTest, "AudioWidgetToolkit.AnalyzerRack.LayoutRoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FAudioToolkitAnalyzerRackLayoutRoundTripTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	const FName UnitTypeName("AudioWidgetToolkitTests.RackUnit");
	int32 NumUnitsBuilt = 0;

	auto RegisterUnitType = [UnitTypeName, &NumUnitsBuilt](bool bInOpenByDefault)
	{
		FAudioToolkitAnalyzerRackUnitType UnitType = MakeTestUnitType(UnitTypeName);
		UnitType.AcceptedData = { FAudioToolkitAnalyzerRackAcceptedData::Make<float>(EAudioDataProviderKind::Value) };
		UnitType.bOpenByDefault = bInOpenByDefault;
		UnitType.MakeUnit = [&NumUnitsBuilt](const FAudioToolkitAnalyzerRackUnitParams& InParams)
		{
			++NumUnitsBuilt;

			return MakeShared<FTestRackUnit>(InParams);
		};

		return FAudioToolkitAnalyzerRackUnitRegistry::Get().RegisterUnitType(MoveTemp(UnitType));
	};

	FAudioToolkitAnalyzerRackSettings SavedSettings;
	int32 NumSettingsChanged = 0;

	FAudioToolkitAnalyzerRackParams Params;
	Params.Providers = { MakeShared<TTestValueProvider<float>>() };
	Params.LayoutName = "AudioWidgetToolkitTests_Rack";
	Params.OnSettingsChanged.BindLambda([&SavedSettings, &NumSettingsChanged](const FAudioToolkitAnalyzerRackSettings& InSettings)
	{
		SavedSettings = InSettings;
		++NumSettingsChanged;
	});

	// The first rack's default layout leaves the unit's tab closed.
	FAudioToolkitAnalyzerRackUnitTypeHandle UnitTypeHandle = RegisterUnitType(false /*bInOpenByDefault*/);

	if (!TestTrue(TEXT("Unit type registered"), UnitTypeHandle.IsValid()))
	{
		return false;
	}

	ON_SCOPE_EXIT
	{
		FAudioToolkitAnalyzerRackUnitRegistry::Get().UnregisterUnitType(UnitTypeHandle);
	};

	const TSharedRef<FAudioToolkitAnalyzerRack> FirstRack = MakeShared<FAudioToolkitAnalyzerRack>(Params);
	const TSharedRef<SDockTab> FirstHostTab = SNew(SDockTab);

	// The host's tab holds the rack's widget, as a host does.
	FirstHostTab->SetContent(FirstRack->CreateWidget(FirstHostTab, FSpawnTabArgs(nullptr, FTabId("AudioWidgetToolkitTests.RackHost"))));

	TestEqual(TEXT("Closed tab builds no unit"), NumUnitsBuilt, 0);

	FirstHostTab->RequestCloseTab();

	if (!TestTrue(TEXT("Host tab close saves the layout"), NumSettingsChanged > 0 && !SavedSettings.Layout.IsEmpty()))
	{
		return false;
	}

	TestEqual(TEXT("Rack settings hold the saved layout"), FirstRack->GetSettings().Layout, SavedSettings.Layout);

	// The second rack's default layout would open the tab; the saved layout keeps it closed.
	FAudioToolkitAnalyzerRackUnitRegistry::Get().UnregisterUnitType(UnitTypeHandle);
	UnitTypeHandle = RegisterUnitType(true /*bInOpenByDefault*/);

	if (!TestTrue(TEXT("Unit type registered again"), UnitTypeHandle.IsValid()))
	{
		return false;
	}

	Params.Settings = SavedSettings;

	const TSharedRef<FAudioToolkitAnalyzerRack> SecondRack = MakeShared<FAudioToolkitAnalyzerRack>(Params);
	const TSharedRef<SDockTab> SecondHostTab = SNew(SDockTab);

	SecondHostTab->SetContent(SecondRack->CreateWidget(SecondHostTab, FSpawnTabArgs(nullptr, FTabId("AudioWidgetToolkitTests.RackHost"))));

	TestEqual(TEXT("Saved layout restored over the default"), NumUnitsBuilt, 0);

	return true;
}

// A rack rebuilt in a second host tab ignores the first tab's closing.
// A rack released while its tab is open still hands its layout to the host.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackHostTabLifetimeTest, "AudioWidgetToolkit.AnalyzerRack.HostTabLifetime", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FAudioToolkitAnalyzerRackHostTabLifetimeTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	const FName UnitTypeName("AudioWidgetToolkitTests.RackUnit");
	TWeakPtr<FTestRackUnit> LatestUnit;

	FAudioToolkitAnalyzerRackUnitType UnitType = MakeTestUnitType(UnitTypeName);
	UnitType.AcceptedData = { FAudioToolkitAnalyzerRackAcceptedData::Make<float>(EAudioDataProviderKind::Value) };
	UnitType.bOpenByDefault = true;
	UnitType.MakeUnit = [&LatestUnit](const FAudioToolkitAnalyzerRackUnitParams& InParams)
	{
		const TSharedRef<FTestRackUnit> Unit = MakeShared<FTestRackUnit>(InParams);
		LatestUnit = Unit;

		return Unit;
	};

	const FAudioToolkitAnalyzerRackUnitTypeHandle UnitTypeHandle = FAudioToolkitAnalyzerRackUnitRegistry::Get().RegisterUnitType(MoveTemp(UnitType));

	if (!TestTrue(TEXT("Unit type registered"), UnitTypeHandle.IsValid()))
	{
		return false;
	}

	ON_SCOPE_EXIT
	{
		FAudioToolkitAnalyzerRackUnitRegistry::Get().UnregisterUnitType(UnitTypeHandle);
	};

	FAudioToolkitAnalyzerRackSettings SavedSettings;
	int32 NumSettingsChanged = 0;

	FAudioToolkitAnalyzerRackParams Params;
	Params.Providers = { MakeShared<TTestValueProvider<float>>() };
	Params.LayoutName = "AudioWidgetToolkitTests_Rack";
	Params.OnSettingsChanged.BindLambda([&SavedSettings, &NumSettingsChanged](const FAudioToolkitAnalyzerRackSettings& InSettings)
	{
		SavedSettings = InSettings;
		++NumSettingsChanged;
	});

	TSharedPtr<FAudioToolkitAnalyzerRack> Rack = MakeShared<FAudioToolkitAnalyzerRack>(Params);
	const TSharedRef<SDockTab> FirstHostTab = SNew(SDockTab);
	const TSharedRef<SDockTab> SecondHostTab = SNew(SDockTab);

	FirstHostTab->SetContent(Rack->CreateWidget(FirstHostTab, FSpawnTabArgs(nullptr, FTabId("AudioWidgetToolkitTests.RackHost"))));
	TestTrue(TEXT("The host tab holds the rack's unit tab area"), HasDockingArea(FirstHostTab->GetContent()));

	SecondHostTab->SetContent(Rack->CreateWidget(SecondHostTab, FSpawnTabArgs(nullptr, FTabId("AudioWidgetToolkitTests.RackHost"))));
	TestFalse(TEXT("Rebuilding the rack removes its unit tab area from the earlier host tab"), HasDockingArea(FirstHostTab->GetContent()));

	if (!TestTrue(TEXT("The rebuilt rack opens its unit"), LatestUnit.IsValid()))
	{
		return false;
	}

	FirstHostTab->RequestCloseTab();

	TestTrue(TEXT("Closing the earlier host tab keeps the rebuilt rack's unit"), LatestUnit.IsValid());

	SavedSettings = FAudioToolkitAnalyzerRackSettings();
	const int32 NumSettingsChangedBeforeRelease = NumSettingsChanged;
	Rack.Reset();

	TestTrue(TEXT("Releasing the rack with its tab open saves the layout"), NumSettingsChanged > NumSettingsChangedBeforeRelease && !SavedSettings.Layout.IsEmpty());
	TestFalse(TEXT("Releasing the rack closes its unit"), LatestUnit.IsValid());
	TestFalse(TEXT("Releasing the rack removes its unit tab area from its host tab"), HasDockingArea(SecondHostTab->GetContent()));

	return true;
}

// A unit gets the settings its host saved for it, and its edits reach the host through the rack's settings.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackUnitSettingsTest, "AudioWidgetToolkit.AnalyzerRack.UnitSettings", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FAudioToolkitAnalyzerRackUnitSettingsTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	const FName UnitTypeName("AudioWidgetToolkitTests.RackUnit");
	const TSharedRef<TSharedPtr<FTestRackUnit>> BuiltUnit = MakeShared<TSharedPtr<FTestRackUnit>>();

	FAudioToolkitAnalyzerRackUnitType UnitType = MakeTestUnitType(UnitTypeName);
	UnitType.AcceptedData = { FAudioToolkitAnalyzerRackAcceptedData::Make<float>(EAudioDataProviderKind::Value) };
	UnitType.MakeUnit = [BuiltUnit](const FAudioToolkitAnalyzerRackUnitParams& InParams)
	{
		*BuiltUnit = MakeShared<FTestRackUnit>(InParams);

		return BuiltUnit->ToSharedRef();
	};

	const FAudioToolkitAnalyzerRackUnitTypeHandle UnitTypeHandle = FAudioToolkitAnalyzerRackUnitRegistry::Get().RegisterUnitType(MoveTemp(UnitType));

	if (!TestTrue(TEXT("Unit type registered"), UnitTypeHandle.IsValid()))
	{
		return false;
	}

	ON_SCOPE_EXIT
	{
		FAudioToolkitAnalyzerRackUnitRegistry::Get().UnregisterUnitType(UnitTypeHandle);
	};

	int32 NumSettingsChanged = 0;

	FAudioToolkitAnalyzerRackParams Params;
	Params.Providers = { MakeShared<TTestValueProvider<float>>() };
	Params.LayoutName = "AudioWidgetToolkitTests_Rack";
	Params.Settings.UnitSettings.Add(UnitTypeName, TEXT("Saved"));
	Params.OnSettingsChanged.BindLambda([&NumSettingsChanged](const FAudioToolkitAnalyzerRackSettings& InSettings)
	{
		++NumSettingsChanged;
	});

	const TSharedRef<FAudioToolkitAnalyzerRack> Rack = MakeShared<FAudioToolkitAnalyzerRack>(Params);
	const TSharedRef<SDockTab> HostTab = SNew(SDockTab);

	// The default layout opens the unit's tab, which builds the unit.
	const TSharedRef<SWidget> RackWidget = Rack->CreateWidget(HostTab, FSpawnTabArgs(nullptr, FTabId("AudioWidgetToolkitTests.RackHost")));

	if (!TestTrue(TEXT("Unit built"), BuiltUnit->IsValid()))
	{
		return false;
	}

	TestEqual(TEXT("Settings handed to the unit"), (*BuiltUnit)->GetSettingsText(), FString(TEXT("Saved")));

	const int32 NumSettingsChangedBeforeEdit = NumSettingsChanged;
	(*BuiltUnit)->EditSettings(TEXT("Edited"));

	const FString* const RackUnitSettings = Rack->GetSettings().UnitSettings.Find(UnitTypeName);

	TestTrue(TEXT("Edited settings in the rack's settings"), RackUnitSettings != nullptr && *RackUnitSettings == TEXT("Edited"));
	TestEqual(TEXT("Settings changed events"), NumSettingsChanged - NumSettingsChangedBeforeEdit, 1);

	const FName DockTabTypeName("SDockTab");
	const TSharedPtr<SWidget> UnitTab = FindWidgetOfType(RackWidget, DockTabTypeName);

	if (!TestTrue(TEXT("Unit tab found"), UnitTab.IsValid()))
	{
		return false;
	}

	const int32 NumSettingsChangedBeforeUnitTabClose = NumSettingsChanged;
	(*BuiltUnit)->EditSettingsUnreported(TEXT("Pending"));
	StaticCastSharedPtr<SDockTab>(UnitTab)->RequestCloseTab();

	const FString* const UnitTabClosedSettings = Rack->GetSettings().UnitSettings.Find(UnitTypeName);

	TestTrue(TEXT("Edit in progress saved when the unit's tab closes"), UnitTabClosedSettings != nullptr && *UnitTabClosedSettings == TEXT("Pending"));
	TestTrue(TEXT("Host told of the edit saved at the unit's tab closing"), NumSettingsChanged > NumSettingsChangedBeforeUnitTabClose);

	// A second rack whose default layout opens the unit again, for the host tab's closing.
	const TSharedRef<FAudioToolkitAnalyzerRack> SecondRack = MakeShared<FAudioToolkitAnalyzerRack>(Params);
	const TSharedRef<SDockTab> SecondHostTab = SNew(SDockTab);

	SecondHostTab->SetContent(SecondRack->CreateWidget(SecondHostTab, FSpawnTabArgs(nullptr, FTabId("AudioWidgetToolkitTests.RackHost"))));

	const int32 NumSettingsChangedBeforeHostTabClose = NumSettingsChanged;
	(*BuiltUnit)->EditSettingsUnreported(TEXT("PendingAtHostClose"));
	SecondHostTab->RequestCloseTab();

	const FString* const HostTabClosedSettings = SecondRack->GetSettings().UnitSettings.Find(UnitTypeName);

	TestTrue(TEXT("Edit in progress saved when the host's tab closes"), HostTabClosedSettings != nullptr && *HostTabClosedSettings == TEXT("PendingAtHostClose"));
	TestTrue(TEXT("Host told of the edit saved at the host tab's closing"), NumSettingsChanged > NumSettingsChangedBeforeHostTabClose);

	// A third rack, which its host closes before releasing it.
	const TSharedRef<FAudioToolkitAnalyzerRack> ThirdRack = MakeShared<FAudioToolkitAnalyzerRack>(Params);
	const TSharedRef<SDockTab> ThirdHostTab = SNew(SDockTab);

	ThirdHostTab->SetContent(ThirdRack->CreateWidget(ThirdHostTab, FSpawnTabArgs(nullptr, FTabId("AudioWidgetToolkitTests.RackHost"))));

	const int32 NumSettingsChangedBeforeRackClose = NumSettingsChanged;
	(*BuiltUnit)->EditSettingsUnreported(TEXT("PendingAtClose"));
	ThirdRack->Close();

	const FString* const RackClosedSettings = ThirdRack->GetSettings().UnitSettings.Find(UnitTypeName);

	TestTrue(TEXT("Edit in progress saved when the rack closes"), RackClosedSettings != nullptr && *RackClosedSettings == TEXT("PendingAtClose"));
	TestTrue(TEXT("Host told of the edit saved at the rack's closing"), NumSettingsChanged > NumSettingsChangedBeforeRackClose);
	TestFalse(TEXT("Closing the rack removes its unit tab area from its host tab"), HasDockingArea(ThirdHostTab->GetContent()));

	return true;
}

// Samples feed all three built-in units.
// Ready loudness values and channel levels feed the loudness and meter units only, and a host with neither shows none.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackBuiltInUnitsTest, "AudioWidgetToolkit.AnalyzerRack.BuiltInUnitsShowOnlyWhenFed", AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS)
bool FAudioToolkitAnalyzerRackBuiltInUnitsTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	const FName LoudnessName("AudioWidgetToolkit.Loudness");
	const FName MeterName("AudioWidgetToolkit.Meter");
	const FName VectorscopeName("AudioWidgetToolkit.Vectorscope");

	const TSharedRef<IAudioDataProviderHandle> SamplesProvider = MakeTestProvider<FAudioToolkitFixedSampledSequenceView>(EAudioDataProviderKind::Range);
	const TSharedRef<IAudioDataProviderHandle> LoudnessProvider = MakeTestProvider<FAudioToolkitLoudnessValues>(EAudioDataProviderKind::Value);
	const TSharedRef<IAudioDataProviderHandle> LevelsProvider = MakeTestProvider<FAudioToolkitMeterChannelLevels>(EAudioDataProviderKind::Value);

	TestTrue(TEXT("Samples"), GetFedBuiltInUnitTypeNames({ SamplesProvider }) == TArray<FName>({ LoudnessName, MeterName, VectorscopeName }));
	TestTrue(TEXT("Loudness values and channel levels"), GetFedBuiltInUnitTypeNames({ LoudnessProvider, LevelsProvider }) == TArray<FName>({ LoudnessName, MeterName }));
	TestTrue(TEXT("No providers"), GetFedBuiltInUnitTypeNames({}).IsEmpty());

	return true;
}

// The rack's meter shows one bar per delivered channel, and an empty delivery (a reset) keeps the bars.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackMeterUnitChannelsTest, "AudioWidgetToolkit.AnalyzerRack.MeterUnitFollowsChannelCount", AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS)
bool FAudioToolkitAnalyzerRackMeterUnitChannelsTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	const FAudioToolkitAnalyzerRackUnitType* const MeterUnitType = FindRegisteredUnitType("AudioWidgetToolkit.Meter");

	if (!TestNotNull(TEXT("Meter unit type registered"), MeterUnitType))
	{
		return false;
	}

	const TSharedRef<TTestValueProvider<FAudioToolkitMeterChannelLevels>> LevelsProvider = MakeShared<TTestValueProvider<FAudioToolkitMeterChannelLevels>>();
	const TSharedRef<IAudioToolkitAnalyzerRackUnit> Unit = MeterUnitType->MakeUnit(FAudioToolkitAnalyzerRackUnitParams{ .Provider = LevelsProvider });

	const TSharedRef<SAudioToolkitMeterWidget> Meter = GetMeterOfMeterUnit(*Unit);

	LevelsProvider->Deliver(FAudioToolkitMeterChannelLevels{ .Levels = { 0.5f, 0.25f }, .Peaks = { 0.5f, 0.25f } });
	TestEqual(TEXT("Bars after a stereo delivery"), Meter->GetNumChannels(), 2);

	LevelsProvider->Deliver(FAudioToolkitMeterChannelLevels());
	TestEqual(TEXT("Bars after an empty delivery"), Meter->GetNumChannels(), 2);

	LevelsProvider->Deliver(FAudioToolkitMeterChannelLevels{ .Levels = { 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f }, .Peaks = { 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f } });
	TestEqual(TEXT("Bars after a 5.1 delivery"), Meter->GetNumChannels(), 6);

	return true;
}

// A built-in unit applies the settings it was built with and hands them back unchanged, and empty while unedited.
// It builds with its defaults from text it cannot read.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitAnalyzerRackUnitSettingsTextTest, "AudioWidgetToolkit.AnalyzerRack.UnitSettingsText", AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS)
bool FAudioToolkitAnalyzerRackUnitSettingsTextTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitAnalyzerRackTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	const FAudioToolkitAnalyzerRackUnitType* const MeterUnitType = FindRegisteredUnitType("AudioWidgetToolkit.Meter");
	const FAudioToolkitAnalyzerRackUnitType* const LoudnessUnitType = FindRegisteredUnitType("AudioWidgetToolkit.Loudness");

	if (!TestNotNull(TEXT("Meter unit type registered"), MeterUnitType) || !TestNotNull(TEXT("Loudness unit type registered"), LoudnessUnitType))
	{
		return false;
	}

	const TSharedRef<IAudioDataProviderHandle> LevelsProvider = MakeShared<TTestValueProvider<FAudioToolkitMeterChannelLevels>>();
	const TSharedRef<IAudioDataProviderHandle> LoudnessProvider = MakeShared<TTestValueProvider<FAudioToolkitLoudnessValues>>();

	const auto MakeMeterUnit = [MeterUnitType, &LevelsProvider](const FString& InSettingsText)
	{
		return MeterUnitType->MakeUnit(FAudioToolkitAnalyzerRackUnitParams{
			.Provider     = LevelsProvider,
			.SettingsText = InSettingsText });
	};

	FAudioToolkitMeterWidgetSettings MeterSettings;
	MeterSettings.Behavior.RangeStart = -96.0f;
	MeterSettings.Ruler.Side = EAudioToolkitRulerSide::RightOrBottom;

	const TSharedRef<IAudioToolkitAnalyzerRackUnit> MeterUnit = MakeMeterUnit(ExportOverStructDefaults(MeterSettings));
	const FAudioToolkitMeterWidgetSettings& AppliedMeterSettings = GetMeterOfMeterUnit(*MeterUnit)->GetSettings();
	const FString MeterSettingsText = MeterUnit->GetSettingsText();
	const TSharedRef<IAudioToolkitAnalyzerRackUnit> ReloadedMeterUnit = MakeMeterUnit(MeterSettingsText);

	TestEqual(TEXT("Meter range start applied"), AppliedMeterSettings.Behavior.RangeStart, -96.0f);
	TestTrue(TEXT("Meter ruler side applied"), AppliedMeterSettings.Ruler.Side == EAudioToolkitRulerSide::RightOrBottom);
	TestEqual(TEXT("Meter range start reloaded"), GetMeterOfMeterUnit(*ReloadedMeterUnit)->GetSettings().Behavior.RangeStart, -96.0f);
	TestEqual(TEXT("Meter settings round trip"), ReloadedMeterUnit->GetSettingsText(), MeterSettingsText);
	TestEqual(TEXT("Unreadable meter settings"), MakeMeterUnit(TEXT("not settings"))->GetSettingsText(), MakeMeterUnit(FString())->GetSettingsText());
	TestTrue(TEXT("Unedited meter settings are empty"), MakeMeterUnit(FString())->GetSettingsText().IsEmpty());

	FAudioToolkitLoudnessMeterPanelWidgetSettings LoudnessSettings;
	LoudnessSettings.ScaleRange = 40;

	const auto MakeLoudnessUnit = [LoudnessUnitType, &LoudnessProvider](const FString& InSettingsText)
	{
		return LoudnessUnitType->MakeUnit(FAudioToolkitAnalyzerRackUnitParams{
			.Provider     = LoudnessProvider,
			.SettingsText = InSettingsText });
	};

	const TSharedRef<IAudioToolkitAnalyzerRackUnit> LoudnessUnit = MakeLoudnessUnit(ExportOverStructDefaults(LoudnessSettings));
	const int32 AppliedScaleRange = StaticCastSharedRef<SAudioToolkitLoudnessMeterPanelWidget>(LoudnessUnit->GetWidget())->GetSettings().ScaleRange;
	const FString LoudnessSettingsText = LoudnessUnit->GetSettingsText();
	const TSharedRef<IAudioToolkitAnalyzerRackUnit> ReloadedLoudnessUnit = MakeLoudnessUnit(LoudnessSettingsText);
	const int32 ReloadedScaleRange = StaticCastSharedRef<SAudioToolkitLoudnessMeterPanelWidget>(ReloadedLoudnessUnit->GetWidget())->GetSettings().ScaleRange;

	TestEqual(TEXT("Loudness scale range applied"), AppliedScaleRange, 40);
	TestEqual(TEXT("Loudness scale range reloaded"), ReloadedScaleRange, 40);
	TestEqual(TEXT("Loudness settings round trip"), ReloadedLoudnessUnit->GetSettingsText(), LoudnessSettingsText);
	TestTrue(TEXT("Unedited loudness settings are empty"), MakeLoudnessUnit(FString())->GetSettingsText().IsEmpty());

	return true;
}

#undef AUDIO_TOOLKIT_ANALYZER_RACK_TEST_FLAGS

#endif // WITH_DEV_AUTOMATION_TESTS
