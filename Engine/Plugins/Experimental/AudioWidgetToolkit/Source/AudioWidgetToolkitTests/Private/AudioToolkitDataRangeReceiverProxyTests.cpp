// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AudioToolkitTestProvidersAndReceivers.h"
#include "Interfaces/AudioDataRangeReceiverProxy.h"
#include "Misc/AutomationTest.h"
#include "Templates/SharedPointer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::Audio::WidgetToolkit::Tests
{
	using FWindowReceiverProxy = TAudioDataRangeReceiverProxy<FWindowView>;

	// The provider sees the proxy as the receiver: data reaches the target, and the target's view request changes reach the provider.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitRangeReceiverProxyForwards,
		"System.AudioWidgetToolkit.RangeReceiverProxy.ForwardsDataAndViewRequests",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitRangeReceiverProxyForwards::RunTest(const FString&)
	{
		FTestRangeProvider Provider;

		const TSharedRef<FRecordingWindowReceiver> Target = MakeShared<FRecordingWindowReceiver>();
		Target->MaxWindowMs = 400.0f;

		const TSharedRef<FWindowReceiverProxy> Proxy = FWindowReceiverProxy::Make(Target);
		Provider.AddRangeReceiver(Proxy, Target->GetViewRequest());

		// Registration is queued, so this pass applies it.
		// The target's maximum grows the provider's range, so the pass clears the inline receiver before it delivers.
		const TArray<float> DeliveredSamples = { 0.5f, -0.25f, 0.75f, -1.0f };
		Provider.Deliver(FWindowView{
			.SampleData    = DeliveredSamples,
			.NumDimensions = 2,
			.SampleRate    = 48000 });

		UTEST_EQUAL("The target was cleared, then received the delivery", Target->ReceivedWindows.Num(), 2);
		UTEST_TRUE("The delivered samples reach the target unchanged", Target->ReceivedWindows.Last() == DeliveredSamples);
		UTEST_EQUAL("The proxy is registered with the target's view request", Provider.GetDeliveredWindowMsFor(&Proxy.Get()), 50.0f);

		Target->SetDesiredWindowMs(200.0f);
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The target's view request change reached the provider", Provider.GetDeliveredWindowMsFor(&Proxy.Get()), 200.0f);

		return true;
	}

	// Mirrors a widget detaching: RemoveReceiver, then release the proxy before the provider's next pass.
	// That pass applies the queued removal, which clears an inline receiver it can still reach, so it must not reach the target through the released proxy.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitRangeReceiverProxyReleasedBeforeRemovalKeepsTargetData,
		"System.AudioWidgetToolkit.RangeReceiverProxy.ReleasedBeforeRemovalKeepsTargetData",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitRangeReceiverProxyReleasedBeforeRemovalKeepsTargetData::RunTest(const FString&)
	{
		FTestRangeProvider Provider;

		const TSharedRef<FRecordingWindowReceiver> Target = MakeShared<FRecordingWindowReceiver>();

		// The provider's own range, so registering leaves it unchanged and clears nothing.
		Target->MaxWindowMs = 50.0f;

		TSharedPtr<FWindowReceiverProxy> Proxy = FWindowReceiverProxy::Make(Target);

		// Inline registration, so the removal pass would clear the target if it could reach it.
		Provider.AddRangeReceiver(Proxy.ToSharedRef(), Target->GetViewRequest());
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The target received the first delivery", Target->ReceivedWindows.Num(), 1);

		Provider.RemoveReceiver(Proxy.ToSharedRef());
		Proxy.Reset();

		// Data set on the target after detach, before the provider's next pass.
		const TArray<float> ManualSamples = { 0.25f, -0.5f };
		Target->SetData(FWindowView{
			.SampleData    = ManualSamples,
			.NumDimensions = 2,
			.SampleRate    = 48000 });

		// This pass applies the queued removal.
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The removal pass delivered nothing to the target", Target->ReceivedWindows.Num(), 2);
		UTEST_TRUE("The target keeps the data set after detach", Target->ReceivedWindows.Last() == ManualSamples);
		UTEST_EQUAL("The released proxy was pruned", Provider.GetNumReceivers(), 0);

		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
