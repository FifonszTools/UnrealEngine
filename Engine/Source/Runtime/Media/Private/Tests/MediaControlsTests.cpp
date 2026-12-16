// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "IMediaControls.h"
#include "Math/RangeSet.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Timespan.h"

namespace UE::Media::ControlsTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/**
	 * Controls that implement only the required methods. Every optional method keeps the IMediaControls default,
	 * so the tests see the behavior a player gets when it does not override them.
	 */
	class FMinimalControls : public IMediaControls
	{
	public:
		FTimespan Time;
		FTimespan Duration;
		bool bSetRateResult = true;
		bool bSeekResult = true;
		TArray<float> SetRateCalls;
		TArray<FTimespan> SeekCalls;

		virtual bool CanControl(EMediaControl Control) const override { return true; }
		virtual FTimespan GetDuration() const override { return Duration; }
		virtual float GetRate() const override { return SetRateCalls.Num() > 0 ? SetRateCalls.Last() : 0.0f; }
		virtual EMediaState GetState() const override { return EMediaState::Stopped; }
		virtual EMediaStatus GetStatus() const override { return EMediaStatus::None; }
		virtual TRangeSet<float> GetSupportedRates(EMediaRateThinning Thinning) const override { return TRangeSet<float>(); }
		virtual FTimespan GetTime() const override { return Time; }
		virtual bool IsLooping() const override { return false; }
		virtual bool SetLooping(bool Looping) override { return false; }

		virtual bool Seek(const FTimespan& InTime) override
		{
			SeekCalls.Add(InTime);
			return bSeekResult;
		}

		virtual bool SetRate(float Rate) override
		{
			SetRateCalls.Add(Rate);
			return bSetRateResult;
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaControlsDirectionalSeekTest, "Media.Core.Contract.Controls.DirectionalSeekResolvesToAnAbsoluteTime", UE::Media::ControlsTests::TestFlags)
bool FMediaControlsDirectionalSeekTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::ControlsTests;

	FMinimalControls Player;
	IMediaControls& Controls = Player;
	Player.Time = FTimespan::FromSeconds(10.0);
	Player.Duration = FTimespan::FromSeconds(60.0);
	const FTimespan Offset = FTimespan::FromSeconds(3.0);

	// The directional seek is deprecated but still public; it must keep resolving each direction as documented.
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	TestTrue(TEXT("Backward seek succeeds"), Controls.Seek(Offset, EMediaSeekDirection::Backward));
	TestTrue(TEXT("Beginning seek succeeds"), Controls.Seek(Offset, EMediaSeekDirection::Beginning));
	TestTrue(TEXT("End seek succeeds"), Controls.Seek(Offset, EMediaSeekDirection::End));
	TestTrue(TEXT("Forward seek succeeds"), Controls.Seek(Offset, EMediaSeekDirection::Forward));
	Player.bSeekResult = false;
	TestFalse(TEXT("A failing absolute seek makes the directional seek fail"), Controls.Seek(Offset, EMediaSeekDirection::Forward));
	PRAGMA_ENABLE_DEPRECATION_WARNINGS

	if (TestEqual(TEXT("Each directional seek makes one absolute seek"), Player.SeekCalls.Num(), 5))
	{
		TestEqual(TEXT("Backward is current time minus offset"), Player.SeekCalls[0], FTimespan::FromSeconds(7.0));
		TestEqual(TEXT("Beginning is the offset itself"), Player.SeekCalls[1], FTimespan::FromSeconds(3.0));
		TestEqual(TEXT("End is duration minus offset"), Player.SeekCalls[2], FTimespan::FromSeconds(57.0));
		TestEqual(TEXT("Forward is current time plus offset"), Player.SeekCalls[3], FTimespan::FromSeconds(13.0));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
