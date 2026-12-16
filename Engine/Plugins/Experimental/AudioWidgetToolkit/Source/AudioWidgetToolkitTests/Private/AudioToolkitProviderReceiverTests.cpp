// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AudioToolkitTestProvidersAndReceivers.h"
#include "AudioToolkitTestUtils.h"
#include "Async/Async.h"
#include "Containers/Set.h"
#include "DataProviders/AudioToolkitValueProvider.h"
#include "Interfaces/AudioThreadSafeDataReceiver.h"
#include "Interfaces/IAudioDataProviderHandle.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "Templates/SharedPointer.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::Audio::WidgetToolkit::Tests
{
	namespace ProviderReceiverTestsPrivate
	{
		// Records every value delivered through SetData, for any value type.
		template <typename T>
		class TRecordingValueReceiver final : public TAudioThreadSafeDataReceiver<T>
		{
		public:
			virtual void SetData(const T& InData) override
			{
				Received.Add(InData);
			}

			TArray<T> Received;
		};

		// Publishes InValue to one inline and one cross-thread receiver of a TAudioToolkitValueProvider<T>, and checks what each received.
		template <typename T>
		bool TestPublishesValueToBothModes(FAutomationTestBase& InTest, const T& InValue)
		{
			TAudioToolkitValueProvider<T> Provider;
			const TSharedRef<TRecordingValueReceiver<T>> InlineReceiver = MakeShared<TRecordingValueReceiver<T>>();
			const TSharedRef<TRecordingValueReceiver<T>> CrossThreadReceiver = MakeShared<TRecordingValueReceiver<T>>();

			Provider.AddReceiver(InlineReceiver);
			Provider.AddCrossThreadReceiver(CrossThreadReceiver);

			Provider.Publish(InValue);
			CrossThreadReceiver->ReadLatestFromInbox();

			const bool bInlineDelivered = InlineReceiver->Received.Num() == 1 && InlineReceiver->Received[0] == InValue;
			const bool bCrossThreadDelivered = CrossThreadReceiver->Received.Num() == 1 && CrossThreadReceiver->Received[0] == InValue;

			bool bPassed = InTest.TestTrue(TEXT("The inline receiver got the published value"), bInlineDelivered);
			bPassed &= InTest.TestTrue(TEXT("The cross-thread receiver got the published value on read"), bCrossThreadDelivered);
			bPassed &= InTest.TestTrue(TEXT("The provider reports the published value as its latest"), Provider.GetLatestData() == InValue);
			bPassed &= InTest.TestTrue(TEXT("The provider carries the type's product id"), Provider.GetDataTypeId() == TAudioDataTypeId<T>::Get());

			return bPassed;
		}
	}

	// An Immediate receiver is called during the provider's own delivery pass.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderImmediateDeliversDuringPass,
		"System.AudioWidgetToolkit.Provider.Immediate.DeliversDuringPass",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderImmediateDeliversDuringPass::RunTest(const FString&)
	{
		FTestValueProvider Provider;
		const TSharedRef<FRecordingReceiver> Receiver = MakeShared<FRecordingReceiver>();

		Provider.AddReceiver(Receiver);

		Provider.Publish(0.5f);

		UTEST_EQUAL("Immediate receiver was called during the pass", Receiver->Received.Num(), 1);
		UTEST_EQUAL("Immediate receiver got the delivered value", Receiver->Received[0], 0.5f);

		return true;
	}

	// A Deferred receiver is not entered during the pass, and only applies data when it reads its inbox.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderDeferredWaitsForRead,
		"System.AudioWidgetToolkit.Provider.Deferred.WaitsForRead",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderDeferredWaitsForRead::RunTest(const FString&)
	{
		FTestValueProvider Provider;
		const TSharedRef<FRecordingReceiver> Receiver = MakeShared<FRecordingReceiver>();

		Provider.AddCrossThreadReceiver(Receiver);

		Provider.Publish(0.5f);
		UTEST_EQUAL("Deferred receiver was not called during the pass", Receiver->Received.Num(), 0);

		Receiver->ReadLatestFromInbox();
		UTEST_EQUAL("Deferred receiver applied the value on read", Receiver->Received.Num(), 1);
		UTEST_EQUAL("Deferred receiver got the delivered value", Receiver->Received[0], 0.5f);

		Receiver->ReadLatestFromInbox();
		UTEST_EQUAL("A second read with nothing new applies nothing", Receiver->Received.Num(), 1);

		return true;
	}

	// Both modes coexist on one provider; this is the meter-plus-scope arrangement.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderMixedModesCoexist,
		"System.AudioWidgetToolkit.Provider.MixedModesCoexist",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderMixedModesCoexist::RunTest(const FString&)
	{
		FTestValueProvider Provider;
		const TSharedRef<FRecordingReceiver> ImmediateReceiver = MakeShared<FRecordingReceiver>();
		const TSharedRef<FRecordingReceiver> DeferredReceiver = MakeShared<FRecordingReceiver>();

		Provider.AddReceiver(ImmediateReceiver);
		Provider.AddCrossThreadReceiver(DeferredReceiver);

		Provider.Publish(0.25f);

		UTEST_EQUAL("Immediate receiver was called during the pass", ImmediateReceiver->Received.Num(), 1);
		UTEST_EQUAL("Deferred receiver was not", DeferredReceiver->Received.Num(), 0);

		DeferredReceiver->ReadLatestFromInbox();
		UTEST_EQUAL("Deferred receiver applied on read", DeferredReceiver->Received.Num(), 1);
		UTEST_EQUAL("Both receivers saw the same value", DeferredReceiver->Received[0], ImmediateReceiver->Received[0]);

		return true;
	}

	// Reading is always safe to call: an Immediate receiver's inbox stays empty.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderReadOnImmediateIsNoOp,
		"System.AudioWidgetToolkit.Provider.Immediate.ReadIsNoOp",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderReadOnImmediateIsNoOp::RunTest(const FString&)
	{
		FTestValueProvider Provider;
		const TSharedRef<FRecordingReceiver> Receiver = MakeShared<FRecordingReceiver>();

		Provider.AddReceiver(Receiver);

		Provider.Publish(0.5f);
		Receiver->ReadLatestFromInbox();
		Receiver->ReadLatestFromInbox();

		UTEST_EQUAL("Reading an Immediate receiver applies nothing extra", Receiver->Received.Num(), 1);

		return true;
	}

	// Removal stops delivery through both paths.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderRemoveStopsDelivery,
		"System.AudioWidgetToolkit.Provider.RemoveStopsDelivery",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderRemoveStopsDelivery::RunTest(const FString&)
	{
		FTestValueProvider Provider;
		const TSharedRef<FRecordingReceiver> Receiver = MakeShared<FRecordingReceiver>();

		Provider.AddCrossThreadReceiver(Receiver);
		Provider.RemoveReceiver(Receiver);

		// Both are queued, and the drain applies them in order, so this pass leaves the provider empty.
		Provider.Publish(0.0f);

		UTEST_EQUAL("Removal dropped the entry", Provider.GetNumReceivers(), 0);

		Provider.Publish(0.5f);
		Receiver->ReadLatestFromInbox();

		UTEST_EQUAL("Nothing was delivered after removal", Receiver->Received.Num(), 0);

		return true;
	}

	// An Immediate receiver's view borrows provider-owned memory, so the pass applying its removal must
	// revoke the borrow by delivering an empty product before dropping the entry.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderRemoveClearsImmediateView,
		"System.AudioWidgetToolkit.Provider.Immediate.RemoveClearsView",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderRemoveClearsImmediateView::RunTest(const FString&)
	{
		FTestValueProvider Provider;
		const TSharedRef<FRecordingReceiver> Receiver = MakeShared<FRecordingReceiver>();

		Provider.AddReceiver(Receiver);
		Provider.Publish(0.5f);

		UTEST_EQUAL("The receiver holds the delivered value", Receiver->Received.Num(), 1);

		// The removal is queued; this pass applies it and must clear the view rather than deliver the new value.
		Provider.RemoveReceiver(Receiver);
		Provider.Publish(0.75f);

		UTEST_EQUAL("The pass applying the removal delivered exactly the clearing value", Receiver->Received.Num(), 2);
		UTEST_EQUAL("The removed receiver's view was cleared to the default product", Receiver->Received[1], 0.0f);

		return true;
	}

	// An Immediate receiver that outlives its provider would be left borrowing freed memory, so the
	// destructor clears every drained entry's view. A still-queued add was never delivered a borrow,
	// so destruction leaves it untouched.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderDestructionClearsImmediateView,
		"System.AudioWidgetToolkit.Provider.Immediate.DestructionClearsView",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderDestructionClearsImmediateView::RunTest(const FString&)
	{
		const TSharedRef<FRecordingReceiver> Receiver = MakeShared<FRecordingReceiver>();

		// Drained registration: the entry holds a borrow when the provider dies.
		{
			FTestValueProvider Provider;
			Provider.AddReceiver(Receiver);
			Provider.Publish(0.5f);
		}

		UTEST_EQUAL("Destruction delivered the clearing value", Receiver->Received.Num(), 2);
		UTEST_EQUAL("The receiver's view was cleared to the default product", Receiver->Received[1], 0.0f);

		// Queued registration: the add never drained, so there is no borrow to revoke.
		{
			FTestValueProvider Provider;
			Provider.AddReceiver(Receiver);
		}

		UTEST_EQUAL("A still-queued registration receives nothing at destruction", Receiver->Received.Num(), 2);

		return true;
	}

	// A Deferred receiver views its own inbox rather than provider memory, so the destructor's borrow
	// sweep must leave it untouched: no inline call, and nothing stored for a later read to apply.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderDestructionLeavesDeferredUntouched,
		"System.AudioWidgetToolkit.Provider.Deferred.DestructionLeavesInboxUntouched",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderDestructionLeavesDeferredUntouched::RunTest(const FString&)
	{
		const TSharedRef<FRecordingReceiver> Receiver = MakeShared<FRecordingReceiver>();

		{
			FTestValueProvider Provider;
			Provider.AddCrossThreadReceiver(Receiver);
			Provider.Publish(0.5f);
			Receiver->ReadLatestFromInbox();

			UTEST_EQUAL("The receiver applied the delivered value", Receiver->Received.Num(), 1);
		}

		Receiver->ReadLatestFromInbox();

		UTEST_EQUAL("Destruction neither called the receiver nor stored into its inbox", Receiver->Received.Num(), 1);

		return true;
	}

	// A receiver destroyed without deregistering is pruned on the next pass rather than crashing.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderExpiredReceiverIsPruned,
		"System.AudioWidgetToolkit.Provider.ExpiredReceiverIsPruned",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderExpiredReceiverIsPruned::RunTest(const FString&)
	{
		FTestValueProvider Provider;

		TSharedPtr<FRecordingReceiver> Receiver = MakeShared<FRecordingReceiver>();
		Provider.AddCrossThreadReceiver(Receiver.ToSharedRef());

		// Registration is queued, so a pass is needed to apply it.
		Provider.Publish(0.0f);

		UTEST_EQUAL("Receiver is registered", Provider.GetNumReceivers(), 1);

		Receiver.Reset();

		Provider.Publish(0.5f);

		UTEST_EQUAL("Expired receiver was pruned during the pass", Provider.GetNumReceivers(), 0);

		return true;
	}

	// An inbox is latest-wins, so a receiver that reads slower than the provider delivers skips intermediate values.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderDeferredIsLatestWins,
		"System.AudioWidgetToolkit.Provider.Deferred.LatestWins",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderDeferredIsLatestWins::RunTest(const FString&)
	{
		FTestValueProvider Provider;
		const TSharedRef<FRecordingReceiver> Receiver = MakeShared<FRecordingReceiver>();

		Provider.AddCrossThreadReceiver(Receiver);

		Provider.Publish(0.25f);
		Provider.Publish(0.5f);
		Provider.Publish(0.75f);

		Receiver->ReadLatestFromInbox();

		UTEST_EQUAL("Only one value was applied for three deliveries", Receiver->Received.Num(), 1);
		UTEST_EQUAL("The newest value was applied", Receiver->Received[0], 0.75f);

		return true;
	}

	// The supported cross-thread split: the provider delivers on a worker while the receiver reads on this thread.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderCrossThreadDeferredValue,
		"System.AudioWidgetToolkit.Provider.CrossThread.DeferredValue",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderCrossThreadDeferredValue::RunTest(const FString&)
	{
		constexpr int32 NumDeliveries = 2000;

		FTestValueProvider Provider;
		const TSharedRef<FRecordingReceiver> Receiver = MakeShared<FRecordingReceiver>();

		Provider.AddCrossThreadReceiver(Receiver);

		// Only the worker delivers, and only this thread reads. That is the single-producer/single-consumer contract.
		TFuture<void> Producer = Async(EAsyncExecution::Thread, [&Provider]()
		{
			for (int32 Index = 1; Index <= NumDeliveries; ++Index)
			{
				Provider.Publish(static_cast<float>(Index));
			}
		});

		while (!Producer.IsReady())
		{
			Receiver->ReadLatestFromInbox();
		}

		Producer.Wait();

		// One final read picks up the last delivery if it had not been consumed yet.
		Receiver->ReadLatestFromInbox();

		UTEST_TRUE("The receiver saw at least one value", Receiver->Received.Num() > 0);
		UTEST_EQUAL("The final value applied is the last one delivered", Receiver->Received.Last(), static_cast<float>(NumDeliveries));

		// Latest-wins means values may be skipped, but they must never go backwards or repeat.
		bool bStrictlyIncreasing = true;
		for (int32 Index = 1; Index < Receiver->Received.Num(); ++Index)
		{
			if (Receiver->Received[Index] <= Receiver->Received[Index - 1])
			{
				bStrictlyIncreasing = false;
				break;
			}
		}

		UTEST_TRUE("Applied values are strictly increasing, so no torn or stale read occurred", bStrictlyIncreasing);

		return true;
	}

	// Sample windows across a thread boundary, which exercises the FPatchOutput ring rather than the triple buffer.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderCrossThreadDeferredWindow,
		"System.AudioWidgetToolkit.Provider.CrossThread.DeferredWindow",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderCrossThreadDeferredWindow::RunTest(const FString&)
	{
		constexpr int32 NumDeliveries = 1000;

		FTestRangeProvider Provider;
		const TSharedRef<FRecordingWindowReceiver> Receiver = MakeShared<FRecordingWindowReceiver>();

		Provider.AddCrossThreadRangeReceiver(Receiver, Receiver->GetViewRequest());

		const TArray<float> Source = MakeRamp(16);

		TFuture<void> Producer = Async(EAsyncExecution::Thread, [&Provider, &Source]()
		{
			const FWindowView View = MakeView(Source);

			for (int32 Index = 0; Index < NumDeliveries; ++Index)
			{
				Provider.Deliver(View);
			}
		});

		while (!Producer.IsReady())
		{
			Receiver->ReadLatestFromInbox();
		}

		Producer.Wait();

		Receiver->ReadLatestFromInbox();

		UTEST_TRUE("The receiver saw at least one window", Receiver->ReceivedSampleCounts.Num() > 0);

		// Every delivered window must be bounded by the inbox capacity, never a partial or torn read. The read
		// adopting the ring sized at registration may refresh the borrow with one empty window; no other may be empty.
		int32 NumEmptyWindows = 0;
		bool bAllWindowsBounded = true;
		for (const int32 SampleCount : Receiver->ReceivedSampleCounts)
		{
			if (SampleCount == 0)
			{
				++NumEmptyWindows;
			}
			else if (SampleCount < 0 || SampleCount > FMath::RoundToInt(Receiver->DesiredWindowMs))
			{
				bAllWindowsBounded = false;
				break;
			}
		}

		UTEST_TRUE("Every delivered window is within the inbox capacity", bAllWindowsBounded);
		UTEST_TRUE("At most the one adoption refresh is empty", NumEmptyWindows <= 1);
		UTEST_TRUE("At least one real window arrived", Receiver->ReceivedSampleCounts.Num() > NumEmptyWindows);

		return true;
	}

	// A range receiver's delivered window is capped by the aggregate across all receivers.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitRangeProviderResolvesDeliveredWindow,
		"System.AudioWidgetToolkit.RangeProvider.ResolvesDeliveredWindow",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitRangeProviderResolvesDeliveredWindow::RunTest(const FString&)
	{
		FTestRangeProvider Provider;

		const TSharedRef<FRecordingWindowReceiver> SmallReceiver = MakeShared<FRecordingWindowReceiver>();
		SmallReceiver->DesiredWindowMs = 20.0f;
		SmallReceiver->MaxWindowMs = 100.0f;

		const TSharedRef<FRecordingWindowReceiver> LargeReceiver = MakeShared<FRecordingWindowReceiver>();
		LargeReceiver->DesiredWindowMs = 300.0f;
		LargeReceiver->MaxWindowMs = 400.0f;

		Provider.AddRangeReceiver(SmallReceiver, SmallReceiver->GetViewRequest());
		Provider.AddRangeReceiver(LargeReceiver, LargeReceiver->GetViewRequest());

		// Registration is queued, so a pass is needed before the windows resolve.
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The aggregate window is the largest receiver max", Provider.GetAppliedRequiredWindowMs(), 400.0f);
		UTEST_EQUAL("Each receiver keeps its own desired window", Provider.GetDeliveredWindowMsFor(&SmallReceiver.Get()), 20.0f);
		UTEST_EQUAL("A receiver asking under the aggregate is unclamped", Provider.GetDeliveredWindowMsFor(&LargeReceiver.Get()), 300.0f);

		return true;
	}

	// A Deferred range receiver's inbox must be sized at registration, or its data is silently dropped.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitRangeProviderSizesDeferredInbox,
		"System.AudioWidgetToolkit.RangeProvider.SizesDeferredInbox",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitRangeProviderSizesDeferredInbox::RunTest(const FString&)
	{
		FTestRangeProvider Provider;
		const TSharedRef<FRecordingWindowReceiver> Receiver = MakeShared<FRecordingWindowReceiver>();

		Provider.AddCrossThreadRangeReceiver(Receiver, Receiver->GetViewRequest());

		const TArray<float> Source = MakeRamp(16);
		Provider.Deliver(MakeView(Source));

		Receiver->ReadLatestFromInbox();

		UTEST_EQUAL("The window arrived, so the inbox was sized at registration", Receiver->ReceivedSampleCounts.Num(), 1);
		UTEST_EQUAL("The full window arrived", Receiver->ReceivedSampleCounts[0], Source.Num());

		return true;
	}

	// Regression test: a window change republishes the inbox ring. The swap is adopted on the receiver's own
	// thread at its next read, windows still in the old ring are abandoned, and delivery resumes in the new ring.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitRangeProviderResizeAdoptedOnRead,
		"System.AudioWidgetToolkit.RangeProvider.ResizeAdoptedOnRead",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitRangeProviderResizeAdoptedOnRead::RunTest(const FString&)
	{
		FTestRangeProvider Provider;
		const TSharedRef<FRecordingWindowReceiver> Receiver = MakeShared<FRecordingWindowReceiver>();

		Provider.AddCrossThreadRangeReceiver(Receiver, Receiver->GetViewRequest());

		const TArray<float> Source = MakeRamp(16);
		Provider.Deliver(MakeView(Source));
		Receiver->ReadLatestFromInbox();

		UTEST_EQUAL("The receiver received the first window", Receiver->ReceivedSampleCounts.Num(), 1);

		// This delivery sits unread in the old ring. Moving the view window changes the inbox capacity, which
		// republishes the ring and abandons it. The recompute is queued, so a pass is needed to apply it.
		// The adopting read replaces the abandoned window with an empty refresh, so the borrow never dangles.
		Provider.Deliver(MakeView(Source));
		Receiver->SetDesiredWindowMs(120.0f);
		Provider.Deliver(FWindowView());
		Receiver->ReadLatestFromInbox();

		UTEST_EQUAL("The adopting read delivers the refresh in place of the abandoned window", Receiver->ReceivedSampleCounts.Num(), 2);
		UTEST_EQUAL("The refresh is empty", Receiver->ReceivedSampleCounts[1], 0);

		// A recompute that lands on the same capacity must not republish, or this pending window would be lost too.
		Provider.Deliver(MakeView(Source));
		Receiver->SetDesiredWindowMs(120.0f);
		Provider.Deliver(FWindowView());
		Receiver->ReadLatestFromInbox();

		UTEST_EQUAL("Delivery resumes in the adopted ring", Receiver->ReceivedSampleCounts.Num(), 3);
		UTEST_EQUAL("The full window arrived", Receiver->ReceivedSampleCounts[2], Source.Num());

		return true;
	}

	// A view request that raced ahead of its registration is applied once the Add lands, not silently dropped.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitRangeProviderEarlyViewRequestApplies,
		"System.AudioWidgetToolkit.RangeProvider.EarlyViewRequestApplies",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitRangeProviderEarlyViewRequestApplies::RunTest(const FString&)
	{
		FTestRangeProvider Provider;
		const TSharedRef<FRecordingWindowReceiver> Receiver = MakeShared<FRecordingWindowReceiver>();

		// The arrival order a cross-thread broadcast during wiring can produce: the view request lands ahead of the Add.
		FAudioToolkitViewRequest RacedRequest = Receiver->GetViewRequest();
		RacedRequest.ViewRange = { -120.0, 0.0 };

		Provider.EnqueueViewRequestFor(Receiver, RacedRequest);
		Provider.AddRangeReceiver(Receiver, Receiver->GetViewRequest());

		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The raced view request applied to the registered entry", Provider.GetDeliveredWindowMsFor(&Receiver.Get()), 120.0f);

		return true;
	}

	// Losing the receiver whose envelope holds the aggregate up must shrink the domain back down, through both
	// exits: an explicit removal and an expiry pruned on delivery.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitRangeProviderAggregateShrinksOnRemoval,
		"System.AudioWidgetToolkit.RangeProvider.AggregateShrinksOnRemoval",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitRangeProviderAggregateShrinksOnRemoval::RunTest(const FString&)
	{
		FTestRangeProvider Provider;

		const TSharedRef<FRecordingWindowReceiver> SmallReceiver = MakeShared<FRecordingWindowReceiver>();
		SmallReceiver->DesiredWindowMs = 20.0f;
		SmallReceiver->MaxWindowMs = 100.0f;

		TSharedPtr<FRecordingWindowReceiver> LargeReceiver = MakeShared<FRecordingWindowReceiver>();
		LargeReceiver->DesiredWindowMs = 300.0f;
		LargeReceiver->MaxWindowMs = 400.0f;

		Provider.AddRangeReceiver(SmallReceiver, SmallReceiver->GetViewRequest());
		Provider.AddRangeReceiver(LargeReceiver.ToSharedRef(), LargeReceiver->GetViewRequest());

		// Registration is queued, so a pass is needed before the windows resolve.
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The aggregate window covers the largest receiver max", Provider.GetAppliedRequiredWindowMs(), 400.0f);

		// An explicit removal implies a recompute on the next pass.
		Provider.RemoveReceiver(LargeReceiver.ToSharedRef());
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("Removing the largest receiver shrinks the aggregate", Provider.GetAppliedRequiredWindowMs(), 100.0f);

		// Re-add, then let it expire instead: pruning on delivery must shrink the aggregate the same way.
		Provider.AddRangeReceiver(LargeReceiver.ToSharedRef(), LargeReceiver->GetViewRequest());
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("Re-adding grows the aggregate again", Provider.GetAppliedRequiredWindowMs(), 400.0f);

		LargeReceiver.Reset();
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("An expired receiver shrinks the aggregate when pruned", Provider.GetAppliedRequiredWindowMs(), 100.0f);

		return true;
	}

	// RemoveReceiver unbinds the view-request delegate on the caller's thread through the provider's registry
	// hook, so a receiver broadcasting after its removal reaches nothing.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitRangeProviderRemovalUnbindsViewRequestDelegate,
		"System.AudioWidgetToolkit.RangeProvider.RemovalUnbindsViewRequestDelegate",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitRangeProviderRemovalUnbindsViewRequestDelegate::RunTest(const FString&)
	{
		FTestRangeProvider Provider;

		const TSharedRef<FRecordingWindowReceiver> Receiver = MakeShared<FRecordingWindowReceiver>();
		Receiver->MaxWindowMs = 400.0f;

		Provider.AddRangeReceiver(Receiver, Receiver->GetViewRequest());
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The receiver's envelope grew the aggregate", Provider.GetAppliedRequiredWindowMs(), 400.0f);
		UTEST_TRUE("The provider is bound to the receiver's delegate", Receiver->OnViewRequestChanged().IsBound());

		Provider.RemoveReceiver(Receiver);

		UTEST_FALSE("Removal unbound the delegate immediately", Receiver->OnViewRequestChanged().IsBound());

		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The removal shrank the aggregate to the baseline", Provider.GetAppliedRequiredWindowMs(), 50.0f);

		// A broadcast from the removed receiver must not reach the provider or move the aggregate.
		Receiver->SetDesiredWindowMs(300.0f);
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The removed receiver is not registered", Provider.GetNumReceivers(), 0);
		UTEST_EQUAL("The aggregate stays at the baseline", Provider.GetAppliedRequiredWindowMs(), 50.0f);

		// A re-add rebinds, and a removal before the queued add has even drained still unbinds: the registry
		// records receivers at the add call, not at the drain.
		Provider.AddRangeReceiver(Receiver, Receiver->GetViewRequest());

		UTEST_TRUE("Re-adding rebinds the delegate", Receiver->OnViewRequestChanged().IsBound());

		Provider.RemoveReceiver(Receiver);

		UTEST_FALSE("Removing a still-queued add unbound the delegate immediately", Receiver->OnViewRequestChanged().IsBound());

		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The receiver is no longer registered after the drain", Provider.GetNumReceivers(), 0);

		return true;
	}

	// A receiver that outlives its provider must be left unbound by the provider's destructor, whether its
	// registration was already drained into the receiver list or still queued as a command.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitRangeProviderDestructionUnbindsViewRequestDelegate,
		"System.AudioWidgetToolkit.RangeProvider.DestructionUnbindsViewRequestDelegate",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitRangeProviderDestructionUnbindsViewRequestDelegate::RunTest(const FString&)
	{
		const TSharedRef<FRecordingWindowReceiver> Receiver = MakeShared<FRecordingWindowReceiver>();

		// Drained registration: the entry lives in the receiver list when the provider dies.
		{
			FTestRangeProvider Provider;
			Provider.AddRangeReceiver(Receiver, Receiver->GetViewRequest());
			Provider.Deliver(FWindowView());
		}

		UTEST_FALSE("A drained registration is unbound by the destructor", Receiver->OnViewRequestChanged().IsBound());

		// Queued registration: the add never drained, but its delegate was already bound at the call.
		{
			FTestRangeProvider Provider;
			Provider.AddRangeReceiver(Receiver, Receiver->GetViewRequest());
		}

		UTEST_FALSE("A still-queued registration is unbound by the destructor", Receiver->OnViewRequestChanged().IsBound());

		// The smoke half: with a stale binding either broadcast would call into the freed provider.
		Receiver->SetDesiredWindowMs(120.0f);

		return true;
	}

	// The generalized range model: a mid-slice of history is delivered as requested, and a request reaching
	// beyond the domain is clamped to it on both edges.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitRangeProviderResolvesNonTrailingRanges,
		"System.AudioWidgetToolkit.RangeProvider.ResolvesNonTrailingRanges",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitRangeProviderResolvesNonTrailingRanges::RunTest(const FString&)
	{
		FTestRangeProvider Provider;

		// A mid-slice of retained history: neither edge anchored to now.
		const TSharedRef<FRecordingWindowReceiver> MidSliceReceiver = MakeShared<FRecordingWindowReceiver>();
		FAudioToolkitViewRequest MidSliceRequest;
		MidSliceRequest.ViewRange = { -400.0, -200.0 };
		MidSliceRequest.MaxViewRange = { -500.0, 0.0 };

		// Requests past both domain edges, so the resolve must clamp rather than grow the capture.
		const TSharedRef<FRecordingWindowReceiver> OverreachingReceiver = MakeShared<FRecordingWindowReceiver>();
		FAudioToolkitViewRequest OverreachingRequest;
		OverreachingRequest.ViewRange = { -900.0, 100.0 };
		OverreachingRequest.MaxViewRange = { -600.0, 0.0 };

		Provider.AddRangeReceiver(MidSliceReceiver, MidSliceRequest);
		Provider.AddRangeReceiver(OverreachingReceiver, OverreachingRequest);

		// Registration is queued, so a pass is needed before the ranges resolve.
		Provider.Deliver(FWindowView());

		UTEST_EQUAL("The domain is the union of the envelopes", Provider.GetAppliedRequiredWindowMs(), 600.0f);

		const FAudioToolkitViewRange MidSliceRange = Provider.GetDeliveredRangeFor(&MidSliceReceiver.Get());
		UTEST_EQUAL("A mid-slice keeps its older edge", MidSliceRange.Min, -400.0);
		UTEST_EQUAL("A mid-slice keeps its newer edge", MidSliceRange.Max, -200.0);

		const FAudioToolkitViewRange OverreachingRange = Provider.GetDeliveredRangeFor(&OverreachingReceiver.Get());
		UTEST_EQUAL("A request older than the domain clamps to the domain floor", OverreachingRange.Min, -600.0);
		UTEST_EQUAL("A request newer than now clamps to now", OverreachingRange.Max, 0.0);

		return true;
	}

	// The handle's open identity: GetDataTypeId names the product and GetProviderKind names the delivery
	// shape, so wiring code can route a type-erased provider without knowing its concrete type.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderHandleIdentity,
		"System.AudioWidgetToolkit.Provider.HandleIdentity",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderHandleIdentity::RunTest(const FString&)
	{
		FTestValueProvider ValueProvider;
		FTestRangeProvider RangeProvider;

		const IAudioDataProviderHandle& ValueHandle = ValueProvider;
		const IAudioDataProviderHandle& RangeHandle = RangeProvider;

		UTEST_TRUE("A float provider carries the float product id", ValueHandle.GetDataTypeId() == TAudioDataTypeId<float>::Get());
		UTEST_TRUE("A window provider carries the sampled-sequence product id", RangeHandle.GetDataTypeId() == TAudioDataTypeId<FWindowView>::Get());
		UTEST_TRUE("Distinct products carry distinct ids", ValueHandle.GetDataTypeId() != RangeHandle.GetDataTypeId());

		UTEST_TRUE("A value provider reports the Value delivery shape", ValueHandle.GetProviderKind() == EAudioDataProviderKind::Value);
		UTEST_TRUE("A range provider reports the Range delivery shape", RangeHandle.GetProviderKind() == EAudioDataProviderKind::Range);

		return true;
	}

	// Every simple type opted in for the generic value provider delivers in both modes and carries its own product id.
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAudioToolkitProviderValueProviderSimpleTypes,
		"System.AudioWidgetToolkit.Provider.ValueProvider.SimpleTypes",
		EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
	bool FAudioToolkitProviderValueProviderSimpleTypes::RunTest(const FString&)
	{
		using namespace ProviderReceiverTestsPrivate;

		UTEST_TRUE("A double publishes to both modes", TestPublishesValueToBothModes<double>(*this, 0.25));
		UTEST_TRUE("A bool publishes to both modes", TestPublishesValueToBothModes<bool>(*this, true));
		UTEST_TRUE("An int32 publishes to both modes", TestPublishesValueToBothModes<int32>(*this, 7));
		UTEST_TRUE("An FVector2D publishes to both modes", TestPublishesValueToBothModes<FVector2D>(*this, FVector2D(0.25, 0.75)));

		const TSet<FName> TypeIds = { TAudioDataTypeId<float>::Get(), TAudioDataTypeId<double>::Get(), TAudioDataTypeId<bool>::Get(), TAudioDataTypeId<int32>::Get(), TAudioDataTypeId<FVector2D>::Get() };
		UTEST_EQUAL("Each simple type carries a distinct product id", TypeIds.Num(), 5);

		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
