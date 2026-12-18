// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "DSP/Dsp.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Layout/ArrangedChildren.h"
#include "Layout/ArrangedWidget.h"
#include "Layout/Geometry.h"
#include "Math/Interval.h"
#include "Misc/AutomationTest.h"
#include "Settings/AudioToolkitMeterChannel.h"
#include "Settings/AudioToolkitMeterWidgetSettings.h"
#include "Utils/AudioToolkitValueMapper.h"
#include "WidgetInterfaces/IAudioToolkitProceduralFill.h"
#include "Widgets/SAudioToolkitMeterWidget.h"

#if WITH_DEV_AUTOMATION_TESTS

// The meter builds a text readout, whose style needs a running Slate application.
#define AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS (EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

namespace AudioToolkitMeterWidgetTestsPrivate
{
	// Procedural fill content that draws nothing; the tests only count how many the meter makes.
	class FTestProceduralFill : public UE::Audio::WidgetToolkit::IAudioToolkitProceduralFill
	{
	public:
		// IAudioToolkitProceduralFill interface overrides
		virtual void Update(FIntPoint InPixelSize, double InTime) override
		{
		}

		virtual TSharedPtr<const ISlateViewport> GetViewport() const override
		{
			return nullptr;
		}
	};

	// Returns the geometry of every visible widget of type InType under InWidget, arranged within InGeometry.
	TArray<FArrangedWidget> FindArrangedWidgets(const SWidget& InWidget, const FGeometry& InGeometry, FName InType)
	{
		TArray<FArrangedWidget> Found;

		FArrangedChildren ArrangedChildren(EVisibility::Visible);
		InWidget.ArrangeChildren(InGeometry, ArrangedChildren);

		for (int32 ChildIndex = 0; ChildIndex < ArrangedChildren.Num(); ++ChildIndex)
		{
			const FArrangedWidget& Child = ArrangedChildren[ChildIndex];
			if (Child.Widget->GetType() == InType)
			{
				Found.Add(Child);
			}

			Found.Append(FindArrangedWidgets(*Child.Widget, Child.Geometry, InType));
		}

		return Found;
	}
}

// A value step rounds only the readout: the bar follows the level continuously, so a falling level moves it smoothly.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetBarIgnoresValueStepTest, "AudioWidgetToolkit.MeterWidget.BarIgnoresValueStep", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetBarIgnoresValueStepTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	FAudioToolkitMeterWidgetSettings Settings;
	Settings.Behavior.ValueStepSize = 6.0f;

	const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget)
		.Settings(Settings);

	// The same mapping without the step grid: where the bar sits for each level.
	FAudioToolkitValueMapper ContinuousMapper;
	ContinuousMapper.Configure(Settings.Behavior.Mapping, FAudioToolkitValueRange{ .Start = Settings.Behavior.RangeStart, .End = Settings.Behavior.RangeEnd }, 0.0f, Settings.Behavior.CurveExponent);

	// Levels between the 6 dB grid points, which a snapped bar would move to the nearest one.
	for (const float LevelDecibels : { -27.0f, -40.5f, -3.0f })
	{
		Meter->SetData(::Audio::ConvertToLinear(LevelDecibels));

		TestEqual(FString::Printf(TEXT("Bar position at %.1f dB"), LevelDecibels), Meter->GetValueProvider()->GetLatestData(), ContinuousMapper.ToNormalizedContinuous(LevelDecibels), UE_KINDA_SMALL_NUMBER);
	}

	return true;
}

// A new meter is the plain one-bar meter, and a single level keeps it at one channel.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetOneChannelByDefaultTest, "AudioWidgetToolkit.MeterWidget.OneChannelByDefault", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetOneChannelByDefaultTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget);

	TestEqual(TEXT("One channel before any data"), Meter->GetNumChannels(), 1);

	Meter->SetData(0.5f);

	TestEqual(TEXT("One channel after a single level"), Meter->GetNumChannels(), 1);

	return true;
}

// Only the channels set the number of bars: delivered levels fill as many bars as they cover and never add or drop one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetFeedKeepsChannelCountTest, "AudioWidgetToolkit.MeterWidget.FeedKeepsChannelCount", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetFeedKeepsChannelCountTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	// Linear mapping, so the published bar position is the first channel's level itself.
	FAudioToolkitMeterWidgetSettings Settings;
	Settings.Behavior.Mapping = EAudioToolkitValueMapping::Linear;
	Settings.Behavior.RangeStart = 0.0f;
	Settings.Behavior.RangeEnd = 1.0f;

	const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget)
		.Settings(Settings)
		.Channels({ FAudioToolkitMeterChannel(), FAudioToolkitMeterChannel() });

	FAudioToolkitMeterChannelLevels SixChannels;
	SixChannels.Levels = { 0.25f, 0.5f, 0.75f, 1.0f, 1.0f, 1.0f };
	SixChannels.Peaks = SixChannels.Levels;

	Meter->SetData(SixChannels);

	TestEqual(TEXT("Two bars after six delivered channels"), Meter->GetNumChannels(), 2);
	TestEqual(TEXT("The first bar shows the first source channel"), Meter->GetValueProvider()->GetLatestData(), 0.25f, UE_KINDA_SMALL_NUMBER);

	Meter->SetData(0.5f);

	TestEqual(TEXT("Two bars after a single level"), Meter->GetNumChannels(), 2);
	TestEqual(TEXT("A single level fills the first bar"), Meter->GetValueProvider()->GetLatestData(), 0.5f, UE_KINDA_SMALL_NUMBER);

	Meter->SetChannels({ FAudioToolkitMeterChannel(), FAudioToolkitMeterChannel(), FAudioToolkitMeterChannel() });

	TestEqual(TEXT("Three bars after three channels"), Meter->GetNumChannels(), 3);

	return true;
}

// Every bar publishes its own position, and a bar past the delivered source channels shows silence.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetBarPositionsTest, "AudioWidgetToolkit.MeterWidget.BarPositionsFollowChannels", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetBarPositionsTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	// Linear mapping, so each published bar position is its channel's level itself.
	FAudioToolkitMeterWidgetSettings Settings;
	Settings.Behavior.Mapping = EAudioToolkitValueMapping::Linear;
	Settings.Behavior.RangeStart = 0.0f;
	Settings.Behavior.RangeEnd = 1.0f;

	TArray<float> PublishedPositions;

	// The third bar starts at a manual level, so its silence comes from the delivery.
	const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget)
		.Settings(Settings)
		.Channels({ FAudioToolkitMeterChannel(), FAudioToolkitMeterChannel(), FAudioToolkitMeterChannel{ .Value = 0.5f } })
		.OnBarPositionsChanged_Lambda([&PublishedPositions](TConstArrayView<float> InBarPositions)
		{
			PublishedPositions = InBarPositions;
		});

	FAudioToolkitMeterChannelLevels TwoChannels;
	TwoChannels.Levels = { 0.25f, 0.75f };
	TwoChannels.Peaks = TwoChannels.Levels;

	Meter->SetData(TwoChannels);

	const TArray<float> ExpectedPositions = { 0.25f, 0.75f, 0.0f };

	if (TestEqual(TEXT("One position per bar"), PublishedPositions.Num(), ExpectedPositions.Num()))
	{
		for (int32 ChannelIndex = 0; ChannelIndex < ExpectedPositions.Num(); ++ChannelIndex)
		{
			TestEqual(FString::Printf(TEXT("Bar %d position"), ChannelIndex), PublishedPositions[ChannelIndex], ExpectedPositions[ChannelIndex], UE_KINDA_SMALL_NUMBER);
		}
	}

	return true;
}

// Removing every bar resets the first-channel position, so listeners do not keep a removed bar's level.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetNoBarsPublishesTravelStartTest, "AudioWidgetToolkit.MeterWidget.NoBarsPublishesTravelStart", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetNoBarsPublishesTravelStartTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	// Linear mapping, so the published bar position is the first channel's level itself.
	FAudioToolkitMeterWidgetSettings Settings;
	Settings.Behavior.Mapping = EAudioToolkitValueMapping::Linear;
	Settings.Behavior.RangeStart = 0.0f;
	Settings.Behavior.RangeEnd = 1.0f;

	const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget)
		.Settings(Settings);

	Meter->SetData(0.5f);

	TestEqual(TEXT("The bar publishes its level"), Meter->GetValueProvider()->GetLatestData(), 0.5f, UE_KINDA_SMALL_NUMBER);

	Meter->SetChannels({});

	TestEqual(TEXT("No bars publish the travel start"), Meter->GetValueProvider()->GetLatestData(), 0.0f);

	return true;
}

// A bar with a start fills from it to a louder level, in travel order under an inverted range, and stays empty below it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetFillRangeTest, "AudioWidgetToolkit.MeterWidget.FillRangeFollowsStart", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetFillRangeTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	// Linear mapping, so each level is its own travel position.
	FAudioToolkitMeterWidgetSettings LinearSettings;
	LinearSettings.Behavior.Mapping = EAudioToolkitValueMapping::Linear;
	LinearSettings.Behavior.RangeStart = 0.0f;
	LinearSettings.Behavior.RangeEnd = 1.0f;

	const TSharedRef<SAudioToolkitMeterWidget> LinearMeter = SNew(SAudioToolkitMeterWidget)
		.Settings(LinearSettings);

	const float Start = 0.5f;

	LinearMeter->SetValueStarts(MakeArrayView(&Start, 1));

	LinearMeter->SetData(0.8f);
	const FFloatInterval AboveStart = LinearMeter->GetBarFillRange(0);

	TestEqual(TEXT("Above its start the fill begins at the start"), AboveStart.Min, 0.5f, UE_KINDA_SMALL_NUMBER);
	TestEqual(TEXT("Above its start the fill ends at the level"), AboveStart.Max, 0.8f, UE_KINDA_SMALL_NUMBER);

	LinearMeter->SetData(0.2f);
	const FFloatInterval BelowStart = LinearMeter->GetBarFillRange(0);

	TestEqual(TEXT("Below its start the fill is empty"), BelowStart.Max - BelowStart.Min, 0.0f);

	// Inverted decibel range: 0 dB at the travel start, so a quieter start maps past a louder level.
	FAudioToolkitMeterWidgetSettings InvertedSettings;
	InvertedSettings.Behavior.Mapping = EAudioToolkitValueMapping::Decibels;
	InvertedSettings.Behavior.RangeStart = 0.0f;
	InvertedSettings.Behavior.RangeEnd = -60.0f;

	const TSharedRef<SAudioToolkitMeterWidget> InvertedMeter = SNew(SAudioToolkitMeterWidget)
		.Settings(InvertedSettings);

	FAudioToolkitValueMapper InvertedMapper;
	InvertedMapper.Configure(InvertedSettings.Behavior.Mapping, FAudioToolkitValueRange{ .Start = InvertedSettings.Behavior.RangeStart, .End = InvertedSettings.Behavior.RangeEnd }, 0.0f, InvertedSettings.Behavior.CurveExponent);

	const float QuietStart = ::Audio::ConvertToLinear(-40.0f);

	InvertedMeter->SetValueStarts(MakeArrayView(&QuietStart, 1));

	InvertedMeter->SetData(::Audio::ConvertToLinear(-20.0f));
	const FFloatInterval InvertedRange = InvertedMeter->GetBarFillRange(0);

	TestEqual(TEXT("Inverted: the fill begins at the louder level"), InvertedRange.Min, InvertedMapper.ToNormalizedContinuous(-20.0f), UE_KINDA_SMALL_NUMBER);
	TestEqual(TEXT("Inverted: the fill ends at the quieter start"), InvertedRange.Max, InvertedMapper.ToNormalizedContinuous(-40.0f), UE_KINDA_SMALL_NUMBER);

	return true;
}

// Each bar gets its own procedural fill, so every bar sizes its fill content to itself.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetProceduralFillPerBarTest, "AudioWidgetToolkit.MeterWidget.ProceduralFillPerBar", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetProceduralFillPerBarTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitMeterWidgetTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	int32 NumMadeFills = 0;

	const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget)
		.Channels({ FAudioToolkitMeterChannel(), FAudioToolkitMeterChannel() });

	Meter->SetProceduralFillFactory([&NumMadeFills]() -> TSharedRef<IAudioToolkitProceduralFill>
	{
		++NumMadeFills;

		return MakeShared<FTestProceduralFill>();
	});

	TestEqual(TEXT("One fill per bar"), NumMadeFills, 2);

	Meter->SetChannels({ FAudioToolkitMeterChannel(), FAudioToolkitMeterChannel(), FAudioToolkitMeterChannel() });

	TestEqual(TEXT("One more fill for the added bar"), NumMadeFills, 3);

	return true;
}

// Both orientations lay out the same channels with the same names; a channel without a name shows its number.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetOrientationTest, "AudioWidgetToolkit.MeterWidget.OrientationKeepsChannels", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetOrientationTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	const TArray<FAudioToolkitMeterChannel> Channels = {
		FAudioToolkitMeterChannel{ .Name = INVTEXT("L") },
		FAudioToolkitMeterChannel{ .Name = INVTEXT("R") },
		FAudioToolkitMeterChannel(),
		FAudioToolkitMeterChannel() };
	const TArray<FString> ExpectedNames = { TEXT("L"), TEXT("R"), FText::AsNumber(3).ToString(), FText::AsNumber(4).ToString() };

	const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget)
		.Channels(Channels);

	const auto TestChannels = [this, &Meter, &ExpectedNames](const TCHAR* InLayoutName)
	{
		if (TestEqual(FString::Printf(TEXT("%s: channel count"), InLayoutName), Meter->GetNumChannels(), 4))
		{
			for (int32 ChannelIndex = 0; ChannelIndex < 4; ++ChannelIndex)
			{
				TestEqual(FString::Printf(TEXT("%s: channel %d name"), InLayoutName, ChannelIndex), Meter->GetChannelDisplayName(ChannelIndex).ToString(), ExpectedNames[ChannelIndex]);
			}
		}
	};

	TestChannels(TEXT("Vertical"));

	FAudioToolkitMeterWidgetSettings HorizontalSettings;
	HorizontalSettings.Orientation = Orient_Horizontal;
	Meter->SetSettings(HorizontalSettings);

	TestChannels(TEXT("Horizontal"));

	return true;
}

// A horizontal bar keeps its desired height when its readout and name make the row taller.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetHorizontalBarHeightTest, "AudioWidgetToolkit.MeterWidget.HorizontalBarKeepsDesiredHeight", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetHorizontalBarHeightTest::RunTest(const FString& InParameters)
{
	using namespace AudioToolkitMeterWidgetTestsPrivate;
	using namespace UE::Audio::WidgetToolkit;

	// Thinner than the readout and name text beside each bar.
	constexpr float BarHeight = 4.0f;

	FAudioToolkitMeterWidgetSettings Settings;
	Settings.Orientation = Orient_Horizontal;
	Settings.DesiredSize = FVector2D(100.0, BarHeight);

	const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget)
		.Settings(Settings)
		.Channels({ FAudioToolkitMeterChannel{ .Name = INVTEXT("L") }, FAudioToolkitMeterChannel{ .Name = INVTEXT("R") } });

	Meter->SlatePrepass(1.0f);

	const FGeometry MeterGeometry = FGeometry::MakeRoot(Meter->GetDesiredSize(), FSlateLayoutTransform());
	const TArray<FArrangedWidget> Bars = FindArrangedWidgets(*Meter, MeterGeometry, TEXT("SAudioToolkitMeterBarWidget"));

	if (TestEqual(TEXT("One bar per channel"), Bars.Num(), 2))
	{
		for (int32 BarIndex = 0; BarIndex < Bars.Num(); ++BarIndex)
		{
			TestEqual(FString::Printf(TEXT("Bar %d height"), BarIndex), Bars[BarIndex].Geometry.GetLocalSize().Y, BarHeight, UE_KINDA_SMALL_NUMBER);
		}
	}

	return true;
}

// A meter takes no right click unless its owner enables the options menu, so a meter in a game UI never opens one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetOptionsMenuOffByDefaultTest, "AudioWidgetToolkit.MeterWidget.OptionsMenuOffByDefault", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetOptionsMenuOffByDefaultTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget);

	const FPointerEvent RightClick(
		0 /*InPointerIndex*/,
		FVector2f::ZeroVector,
		FVector2f::ZeroVector,
		TSet<FKey>(),
		EKeys::RightMouseButton,
		0.0f /*InWheelDelta*/,
		FModifierKeysState());

	TestFalse(TEXT("Right click handled"), Meter->OnMouseButtonUp(FGeometry(), RightClick).IsEventHandled());

	return true;
}

// Settings pushed by the owner are what GetSettings returns and are not reported back; only an edit in the options menu is.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAudioToolkitMeterWidgetPushedSettingsNotReportedTest, "AudioWidgetToolkit.MeterWidget.PushedSettingsNotReported", AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS)
bool FAudioToolkitMeterWidgetPushedSettingsNotReportedTest::RunTest(const FString& InParameters)
{
	using namespace UE::Audio::WidgetToolkit;

	int32 NumSettingsChanged = 0;

	const TSharedRef<SAudioToolkitMeterWidget> Meter = SNew(SAudioToolkitMeterWidget)
		.EnableOptionsMenu(true)
		.OnSettingsChanged_Lambda([&NumSettingsChanged](const FAudioToolkitMeterWidgetSettings& InSettings)
		{
			++NumSettingsChanged;
		});

	FAudioToolkitMeterWidgetSettings Settings;
	Settings.Behavior.RangeStart = -96.0f;
	Settings.Ruler.Step = 6.0f;
	Settings.Ruler.Side = EAudioToolkitRulerSide::RightOrBottom;
	Meter->SetSettings(Settings);

	TestEqual(TEXT("Range start"), Meter->GetSettings().Behavior.RangeStart, -96.0f);
	TestEqual(TEXT("Ruler step"), Meter->GetSettings().Ruler.Step, 6.0f);
	TestTrue(TEXT("Ruler side"), Meter->GetSettings().Ruler.Side == EAudioToolkitRulerSide::RightOrBottom);
	TestEqual(TEXT("Settings changed events"), NumSettingsChanged, 0);

	return true;
}

#undef AUDIO_TOOLKIT_METER_WIDGET_TEST_FLAGS

#endif // WITH_DEV_AUTOMATION_TESTS
