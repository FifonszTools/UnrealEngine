// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GenericPlatform/AsyncInputConsumer.h"
#include "GenericPlatform/GenericPlatformInputEvent.h"

#include "Async/Async.h"
#include "Containers/Array.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Math/Vector.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"
#include "Misc/Optional.h"
#include "UObject/NameTypes.h"

#include <atomic>

#if WITH_DEV_AUTOMATION_TESTS

// Unit coverage for FAsyncInputConsumer's drain + analog-coalescing logic. Everything here runs
// on the calling thread with hand-built FGenericPlatformInputEvents — no real input device, no
// input thread, no Slate. The coalescing path is the subtle, recently-added piece (it is what stops
// the input thread oversampling absolute analog axes and inflating stick/camera values past 1.0 when
// the game thread runs slower than the input thread), so most cases target it.

namespace UE::AsyncInputConsumerTest::Private
{
	// Records what the base class dispatched, so a test can assert on the drained-and-(maybe)-coalesced
	// stream. bCoalesceAnalogAxisInput is exposed through the constructor so each test picks the mode.
	class FRecordingConsumer final : public FAsyncInputConsumer
	{
	public:
		explicit FRecordingConsumer(bool bInCoalesceAnalog)
		{
			bCoalesceAnalogAxisInput = bInCoalesceAnalog;
		}

		struct FRecordedAnalog
		{
			FName           KeyName;
			FInputDeviceId  InputDevice;
			float           AnalogValue = 0.0f;
			FPlatformUserId ResolvedUser;
		};

		// Ordered log of every analog sample dispatched this drain.
		TArray<FRecordedAnalog> Analogs;

		// Ordered log of every key-down KeyCode dispatched (stands in for "non-analog, must stay FIFO").
		TArray<int32> KeyDowns;

		// Ordered log of every motion sample dispatched this drain.
		TArray<FInputEventMotion> Motions;

		// Single combined order log so a test can assert relative ordering across event kinds.
		// 'A' = analog, 'K' = key down, 'M' = motion.
		TArray<TCHAR> Order;

		void Reset()
		{
			Analogs.Reset();
			KeyDowns.Reset();
			Motions.Reset();
			Order.Reset();
		}

		virtual void OnControllerAnalog(uint64 /*EventTimestamp*/, const FInputEventControllerAnalog& Event) override
		{
			// Resolves through FAsyncInputConsumer's own DeviceUserAtDrain/ResolveEventPlatformUser,
			// so tests below can assert on that machinery's ordering directly. Note this is NOT what
			// FGameThreadInputEventConsumer does in production anymore - it dispatches Payload.PlatformUser
			// as-is (see GameThreadInputEventConsumerTest.cpp for coverage of that path).
			Analogs.Add({ Event.KeyName, Event.InputDevice, Event.AnalogValue, ResolveEventPlatformUser(Event.InputDevice, Event.PlatformUser) });
			Order.Add(TCHAR('A'));
		}

		virtual void OnKeyDown(uint64 /*EventTimestamp*/, const FInputEventKeyDown& Event) override
		{
			KeyDowns.Add(Event.KeyCode);
			Order.Add(TCHAR('K'));
		}

		virtual void OnMotion(uint64 /*EventTimestamp*/, const FInputEventMotion& Event) override
		{
			Motions.Add(Event);
			Order.Add(TCHAR('M'));
		}
	};

	// Build + enqueue a controller-analog sample. Mirrors how FMultiThreadedInputMessageHandler
	// constructs the payload (Emplace into the variant), but with a fixed timestamp.
	void EnqueueAnalog(FAsyncInputConsumer& Consumer, FName KeyName, FInputDeviceId Device, float Value, uint64 Timestamp = 1)
	{
		FGenericPlatformInputEvent Event;
		Event.EventTimestamp = Timestamp;
		Event.Payload.Emplace<FInputEventControllerAnalog>(FInputEventControllerAnalog{ KeyName, FPlatformUserId(), Device, Value });
		Consumer.EnqueueEvent(MoveTemp(Event));
	}

	void EnqueueFlush(FAsyncInputConsumer& Consumer, uint64 Timestamp)
	{
		FGenericPlatformInputEvent Event;
		Event.EventTimestamp = Timestamp;
		Event.Payload.Emplace<FInputEventFlush>(FInputEventFlush{ EInputFlushReason::Requested });
		Consumer.EnqueueEvent(MoveTemp(Event));
	}

	void EnqueueKeyDown(FAsyncInputConsumer& Consumer, int32 KeyCode, uint64 Timestamp = 1)
	{
		FGenericPlatformInputEvent Event;
		Event.EventTimestamp = Timestamp;
		Event.Payload.Emplace<FInputEventKeyDown>(FInputEventKeyDown{ KeyCode, /*CharacterCode*/ 0u, /*bRepeat*/ false });
		Consumer.EnqueueEvent(MoveTemp(Event));
	}

	// Like EnqueueAnalog, but carrying a send-time user and stamped with the real clock, so it
	// sorts against NotifyDeviceMappingChanged records (also real-clock-stamped) the way
	// production events do.
	void EnqueueAnalogNow(FAsyncInputConsumer& Consumer, FName KeyName, FPlatformUserId SendTimeUser, FInputDeviceId Device, float Value)
	{
		FGenericPlatformInputEvent Event;
		Event.EventTimestamp = FPlatformTime::Cycles64();
		Event.Payload.Emplace<FInputEventControllerAnalog>(FInputEventControllerAnalog{ KeyName, SendTimeUser, Device, Value });
		Consumer.EnqueueEvent(MoveTemp(Event));
	}

	FInputDeviceId MakeDevice(int32 Id)
	{
		return FInputDeviceId::CreateFromInternalId(Id);
	}

	// Build + enqueue one motion sample the way FMultiThreadedInputMessageHandler::OnMotionDetected does.
	// Tilt and Gravity stand in for the absolute fields, RotationRate and Acceleration for the rates.
	void EnqueueMotion(FAsyncInputConsumer& Consumer, FInputDeviceId Device, const FVector& Tilt, const FVector& RotationRate, const FVector& Gravity, const FVector& Acceleration, uint64 Timestamp = 1)
	{
		FGenericPlatformInputEvent Event;
		Event.EventTimestamp = Timestamp;
		Event.Payload.Emplace<FInputEventMotion>(FInputEventMotion{ Tilt, RotationRate, Gravity, Acceleration, FPlatformUserId(), Device });
		Consumer.EnqueueEvent(MoveTemp(Event));
	}

	// Re-enters the drain from inside an event handler, standing in for an input handler that opens a
	// modal window or slow-task dialog: the dialog pumps FSlateApplication::TickPlatform, which drains
	// the same consumer again before the outer drain has finished its snapshot. The events it queues
	// first are the input that arrives while the dialog is up.
	class FNestedDrainConsumer final : public FAsyncInputConsumer
	{
	public:
		FNestedDrainConsumer(bool bInCoalesceAnalog, int32 InNestOnKeyCode)
			: NestOnKeyCode(InNestOnKeyCode)
		{
			bCoalesceAnalogAxisInput = bInCoalesceAnalog;
		}

		static constexpr int32 NestedKeyCodeA = 100;
		static constexpr int32 NestedKeyCodeB = 101;

		// Ordered log of every key-down KeyCode dispatched, across both the outer and the nested drain.
		TArray<int32> KeyDowns;

		virtual void OnKeyDown(uint64 /*EventTimestamp*/, const FInputEventKeyDown& Event) override
		{
			KeyDowns.Add(Event.KeyCode);
			if (Event.KeyCode == NestOnKeyCode && !bHasNested)
			{
				bHasNested = true;
				EnqueueKeyDown(*this, NestedKeyCodeA, /*Timestamp*/ 10);
				EnqueueKeyDown(*this, NestedKeyCodeB, /*Timestamp*/ 11);
				ProcessQueuedEvents();
			}
		}

	private:
		int32 NestOnKeyCode;
		bool  bHasNested = false;
	};
}

using namespace UE::AsyncInputConsumerTest::Private;

// A repeated absolute-axis sample for one (axis, device) must collapse to a single dispatch carrying
// the LATEST value. This is the literal regression guard for the "input thread makes the camera too
// fast / too sensitive" bug: replaying every oversampled position would sum past 1.0 in UPlayerInput.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerCoalesceLatestTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.CoalesceLatestSample",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerCoalesceLatestTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ true);
	const FInputDeviceId Device = MakeDevice(1);
	const FName Axis(TEXT("Gamepad_RightX"));

	EnqueueAnalog(Consumer, Axis, Device, 0.20f);
	EnqueueAnalog(Consumer, Axis, Device, 0.50f);
	EnqueueAnalog(Consumer, Axis, Device, 0.80f);
	EnqueueAnalog(Consumer, Axis, Device, 1.00f);

	Consumer.ProcessQueuedEvents();

	TestEqual(TEXT("Four samples for one axis collapse to a single dispatch"), Consumer.Analogs.Num(), 1);
	if (Consumer.Analogs.Num() == 1)
	{
		TestEqual(TEXT("The surviving sample is the latest value"), Consumer.Analogs[0].AnalogValue, 1.00f);
	}
	return true;
}

// Paired stick axes (RightX / RightY) are distinct FNames, so they must NOT collapse into each other:
// each keeps its own latest sample. Guards the (KeyName, InputDevice) tuple key — a name-blind key
// would desync a 2D stick.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerCoalescePairedAxesTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.CoalescePairedAxesIndependent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerCoalescePairedAxesTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ true);
	const FInputDeviceId Device = MakeDevice(1);
	const FName AxisX(TEXT("Gamepad_RightX"));
	const FName AxisY(TEXT("Gamepad_RightY"));

	EnqueueAnalog(Consumer, AxisX, Device, 0.10f);
	EnqueueAnalog(Consumer, AxisY, Device, 0.20f);
	EnqueueAnalog(Consumer, AxisX, Device, 0.30f);
	EnqueueAnalog(Consumer, AxisY, Device, 0.40f);

	Consumer.ProcessQueuedEvents();

	TestEqual(TEXT("Two distinct axes yield two dispatches"), Consumer.Analogs.Num(), 2);

	float LatestX = -1.0f;
	float LatestY = -1.0f;
	for (const FRecordingConsumer::FRecordedAnalog& Sample : Consumer.Analogs)
	{
		if (Sample.KeyName == AxisX) { LatestX = Sample.AnalogValue; }
		else if (Sample.KeyName == AxisY) { LatestY = Sample.AnalogValue; }
	}
	TestEqual(TEXT("RightX keeps its own latest value"), LatestX, 0.30f);
	TestEqual(TEXT("RightY keeps its own latest value"), LatestY, 0.40f);
	return true;
}

// The same axis name reported by two different devices must stay separate — split-screen / multiple
// controllers must not coalesce across each other.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerCoalescePerDeviceTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.CoalescePerDeviceIndependent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerCoalescePerDeviceTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ true);
	const FInputDeviceId Device0 = MakeDevice(1);
	const FInputDeviceId Device1 = MakeDevice(2);
	const FName Axis(TEXT("Gamepad_LeftX"));

	EnqueueAnalog(Consumer, Axis, Device0, 0.25f);
	EnqueueAnalog(Consumer, Axis, Device1, 0.55f);
	EnqueueAnalog(Consumer, Axis, Device0, 0.35f);
	EnqueueAnalog(Consumer, Axis, Device1, 0.65f);

	Consumer.ProcessQueuedEvents();

	TestEqual(TEXT("Same axis on two devices yields two dispatches"), Consumer.Analogs.Num(), 2);

	float Latest0 = -1.0f;
	float Latest1 = -1.0f;
	for (const FRecordingConsumer::FRecordedAnalog& Sample : Consumer.Analogs)
	{
		if (Sample.InputDevice == Device0) { Latest0 = Sample.AnalogValue; }
		else if (Sample.InputDevice == Device1) { Latest1 = Sample.AnalogValue; }
	}
	TestEqual(TEXT("Device 0 keeps its own latest value"), Latest0, 0.35f);
	TestEqual(TEXT("Device 1 keeps its own latest value"), Latest1, 0.65f);
	return true;
}

// Coalescing must only affect analog samples: non-analog events still dispatch, in FIFO order, and the
// single surviving (latest) analog stays in its original position relative to them.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerCoalescePreservesOrderTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.CoalescePreservesNonAnalogOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerCoalescePreservesOrderTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ true);
	const FInputDeviceId Device = MakeDevice(1);
	const FName Axis(TEXT("Gamepad_RightX"));

	// Interleave: key(10), analog(0.2), key(20), analog(0.9). The two analog samples collapse to the
	// latest (0.9) at the position of the LAST analog; both keys survive in order.
	EnqueueKeyDown(Consumer, 10);
	EnqueueAnalog(Consumer, Axis, Device, 0.20f);
	EnqueueKeyDown(Consumer, 20);
	EnqueueAnalog(Consumer, Axis, Device, 0.90f);

	Consumer.ProcessQueuedEvents();

	TestEqual(TEXT("Both key-downs dispatch"), Consumer.KeyDowns.Num(), 2);
	if (Consumer.KeyDowns.Num() == 2)
	{
		TestEqual(TEXT("Key order preserved (first)"), Consumer.KeyDowns[0], 10);
		TestEqual(TEXT("Key order preserved (second)"), Consumer.KeyDowns[1], 20);
	}
	TestEqual(TEXT("Analog collapses to one dispatch"), Consumer.Analogs.Num(), 1);
	if (Consumer.Analogs.Num() == 1)
	{
		TestEqual(TEXT("Surviving analog is the latest value"), Consumer.Analogs[0].AnalogValue, 0.90f);
	}

	// Expected combined order: K(10), K(20), A(0.9) — the analog rides at the LAST analog's slot.
	if (TestEqual(TEXT("Three events dispatched total"), Consumer.Order.Num(), 3) && Consumer.Order.Num() == 3)
	{
		TestEqual(TEXT("Order[0] is a key"),   Consumer.Order[0], TCHAR('K'));
		TestEqual(TEXT("Order[1] is a key"),   Consumer.Order[1], TCHAR('K'));
		TestEqual(TEXT("Order[2] is analog"),  Consumer.Order[2], TCHAR('A'));
	}
	return true;
}

// With coalescing OFF (the base-class default), every analog sample is delivered losslessly and in
// order. Proves the flag actually gates the behavior and that the default path drops nothing.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerNoCoalesceTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.NoCoalesceDeliversEverySample",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerNoCoalesceTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ false);
	const FInputDeviceId Device = MakeDevice(1);
	const FName Axis(TEXT("Gamepad_RightX"));

	EnqueueAnalog(Consumer, Axis, Device, 0.20f);
	EnqueueAnalog(Consumer, Axis, Device, 0.50f);
	EnqueueAnalog(Consumer, Axis, Device, 0.80f);

	Consumer.ProcessQueuedEvents();

	TestEqual(TEXT("Every sample is delivered when coalescing is off"), Consumer.Analogs.Num(), 3);
	if (Consumer.Analogs.Num() == 3)
	{
		TestEqual(TEXT("Sample 0 in order"), Consumer.Analogs[0].AnalogValue, 0.20f);
		TestEqual(TEXT("Sample 1 in order"), Consumer.Analogs[1].AnalogValue, 0.50f);
		TestEqual(TEXT("Sample 2 in order"), Consumer.Analogs[2].AnalogValue, 0.80f);
	}
	return true;
}

// Motion reported on every input-thread poll (a Sony controller through WinDualShock, a GameInput
// sensor) must collapse to ONE dispatch per device per drain, or UPlayerInput::InputMotion sums the
// polls and the turn rate reads (poll rate / frame rate) times too high. The rates are averaged; the
// absolute orientation fields take the latest sample.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerCoalesceMotionTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.CoalesceMotionAveragesRates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerCoalesceMotionTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ true);
	const FInputDeviceId Device = MakeDevice(1);

	EnqueueMotion(Consumer, Device, FVector(10.0, 0.0, 0.0), FVector(2.0, 0.0, 0.0), FVector(0.0, 0.0, -1.0), FVector(0.4, 0.0, 0.0));
	EnqueueMotion(Consumer, Device, FVector(20.0, 0.0, 0.0), FVector(4.0, 0.0, 0.0), FVector(0.0, 0.0, -0.9), FVector(0.2, 0.0, 0.0));
	EnqueueMotion(Consumer, Device, FVector(30.0, 0.0, 0.0), FVector(6.0, 0.0, 0.0), FVector(0.0, 0.0, -0.8), FVector(0.0, 0.0, 0.0));

	Consumer.ProcessQueuedEvents();

	if (TestEqual(TEXT("Three motion samples for one device collapse to a single dispatch"), Consumer.Motions.Num(), 1))
	{
		const FInputEventMotion& Motion = Consumer.Motions[0];
		TestEqual(TEXT("RotationRate is the average of the drain"), Motion.RotationRate, FVector(4.0, 0.0, 0.0));
		TestEqual(TEXT("Acceleration is the average of the drain"), Motion.Acceleration, FVector(0.2, 0.0, 0.0));
		TestEqual(TEXT("Tilt is the latest sample"), Motion.Tilt, FVector(30.0, 0.0, 0.0));
		TestEqual(TEXT("Gravity is the latest sample"), Motion.Gravity, FVector(0.0, 0.0, -0.8));
		TestEqual(TEXT("The dispatch keeps its device"), Motion.InputDevice, Device);
	}
	return true;
}

// Two controllers reporting motion in the same drain must each get their own average; a single-sample
// device passes through untouched. Guards the per-device key and the SampleCount > 1 fast path.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerCoalesceMotionPerDeviceTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.CoalesceMotionPerDeviceIndependent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerCoalesceMotionPerDeviceTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ true);
	const FInputDeviceId DeviceA = MakeDevice(1);
	const FInputDeviceId DeviceB = MakeDevice(2);

	EnqueueMotion(Consumer, DeviceA, FVector::ZeroVector, FVector(1.0, 0.0, 0.0), FVector::ZeroVector, FVector::ZeroVector);
	EnqueueMotion(Consumer, DeviceB, FVector::ZeroVector, FVector(0.0, 5.0, 0.0), FVector::ZeroVector, FVector::ZeroVector);
	EnqueueMotion(Consumer, DeviceA, FVector::ZeroVector, FVector(3.0, 0.0, 0.0), FVector::ZeroVector, FVector::ZeroVector);

	Consumer.ProcessQueuedEvents();

	if (TestEqual(TEXT("Two devices yield two dispatches"), Consumer.Motions.Num(), 2))
	{
		// Device B's single sample keeps its original slot, ahead of device A's last sample.
		TestEqual(TEXT("First dispatch is device B"), Consumer.Motions[0].InputDevice, DeviceB);
		TestEqual(TEXT("A single sample passes through unchanged"), Consumer.Motions[0].RotationRate, FVector(0.0, 5.0, 0.0));
		TestEqual(TEXT("Second dispatch is device A"), Consumer.Motions[1].InputDevice, DeviceA);
		TestEqual(TEXT("Device A's rate is its own average"), Consumer.Motions[1].RotationRate, FVector(2.0, 0.0, 0.0));
	}
	return true;
}

// The surviving motion dispatch rides at the LAST sample's slot; everything else keeps FIFO order.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerCoalesceMotionOrderTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.CoalesceMotionPreservesOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerCoalesceMotionOrderTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ true);
	const FInputDeviceId Device = MakeDevice(1);

	EnqueueKeyDown(Consumer, 10);
	EnqueueMotion(Consumer, Device, FVector::ZeroVector, FVector(1.0, 0.0, 0.0), FVector::ZeroVector, FVector::ZeroVector);
	EnqueueKeyDown(Consumer, 20);
	EnqueueMotion(Consumer, Device, FVector::ZeroVector, FVector(3.0, 0.0, 0.0), FVector::ZeroVector, FVector::ZeroVector);

	Consumer.ProcessQueuedEvents();

	if (TestEqual(TEXT("Three events dispatched total"), Consumer.Order.Num(), 3))
	{
		TestEqual(TEXT("Order[0] is a key"),   Consumer.Order[0], TCHAR('K'));
		TestEqual(TEXT("Order[1] is a key"),   Consumer.Order[1], TCHAR('K'));
		TestEqual(TEXT("Order[2] is motion"),  Consumer.Order[2], TCHAR('M'));
	}
	return true;
}

// With coalescing OFF every motion sample is delivered, in order, unaveraged.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerNoCoalesceMotionTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.NoCoalesceDeliversEveryMotionSample",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerNoCoalesceMotionTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ false);
	const FInputDeviceId Device = MakeDevice(1);

	EnqueueMotion(Consumer, Device, FVector::ZeroVector, FVector(2.0, 0.0, 0.0), FVector::ZeroVector, FVector::ZeroVector);
	EnqueueMotion(Consumer, Device, FVector::ZeroVector, FVector(4.0, 0.0, 0.0), FVector::ZeroVector, FVector::ZeroVector);

	Consumer.ProcessQueuedEvents();

	if (TestEqual(TEXT("Every motion sample is delivered when coalescing is off"), Consumer.Motions.Num(), 2))
	{
		TestEqual(TEXT("Sample 0 in order"), Consumer.Motions[0].RotationRate, FVector(2.0, 0.0, 0.0));
		TestEqual(TEXT("Sample 1 in order"), Consumer.Motions[1].RotationRate, FVector(4.0, 0.0, 0.0));
	}
	return true;
}

// Draining an empty queue is a no-op (no crash, nothing dispatched), and a second drain after more
// input picks up only the new events — i.e. the queue is actually consumed each call.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerDrainSemanticsTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.DrainSemantics",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerDrainSemanticsTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ true);
	const FInputDeviceId Device = MakeDevice(1);
	const FName Axis(TEXT("Gamepad_RightX"));

	// Empty drain.
	Consumer.ProcessQueuedEvents();
	TestEqual(TEXT("Empty drain dispatches nothing"), Consumer.Analogs.Num(), 0);

	// First batch.
	EnqueueAnalog(Consumer, Axis, Device, 0.40f);
	Consumer.ProcessQueuedEvents();
	TestEqual(TEXT("First drain delivers the one sample"), Consumer.Analogs.Num(), 1);

	// Second batch — must not re-deliver the first.
	Consumer.Reset();
	EnqueueAnalog(Consumer, Axis, Device, 0.70f);
	Consumer.ProcessQueuedEvents();
	TestEqual(TEXT("Second drain delivers only the new sample"), Consumer.Analogs.Num(), 1);
	if (Consumer.Analogs.Num() == 1)
	{
		TestEqual(TEXT("Second drain value is the new one"), Consumer.Analogs[0].AnalogValue, 0.70f);
	}
	return true;
}

// A device mapping change must take effect at its position in the event stream, not at notify time.
// This is the disconnect contract: device implementations (FSonyControllers, XInputInterface,
// FGameInputWindowsInputDevice) send the device's final "everything released / analog zero" events
// FIRST and then remap the device to the unpaired user, expecting those events to still resolve to
// the old user. Regression guard for the stuck-input-on-disconnect bug: when the disconnect was
// observed on the consumer's own drain thread (the game thread's top-up poll), an inline fast path
// applied the remap ahead of the just-queued zero events, they resolved to the unpaired user, and
// Slate dropped them — leaving the trigger held forever.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerMappingChangeOrderTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.MappingChangeAppliesAtStreamPosition",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerMappingChangeOrderTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ true);
	const FInputDeviceId Device = MakeDevice(1);
	const FPlatformUserId UserA = FPlatformUserId::CreateFromInternalId(0);
	const FName Axis(TEXT("Gamepad_LeftTriggerAxis"));

	// Claim the drain thread up front, as the game-thread consumer has always done by the time a
	// disconnect arrives. The removed inline fast path keyed off exactly this claim.
	Consumer.ProcessQueuedEvents();

	// Connect: map the device to UserA and drain so the view holds it.
	Consumer.NotifyDeviceMappingChanged(Device, UserA, PLATFORMUSERID_NONE, EInputDeviceConnectionState::Connected);
	Consumer.ProcessQueuedEvents();

	// Disconnect exactly as a device implementation reports it from the drain thread: the final
	// zero event first, the remap to the unpaired user second.
	EnqueueAnalogNow(Consumer, Axis, UserA, Device, 0.0f);
	Consumer.NotifyDeviceMappingChanged(Device, PLATFORMUSERID_NONE, UserA, EInputDeviceConnectionState::Disconnected);
	Consumer.ProcessQueuedEvents();

	TestEqual(TEXT("The pre-remap zero event dispatches"), Consumer.Analogs.Num(), 1);
	if (Consumer.Analogs.Num() == 1)
	{
		TestTrue(TEXT("The zero event resolves to the user the device had when it was produced"), Consumer.Analogs[0].ResolvedUser == UserA);
	}

	// A sample queued after the remap resolves against the new (unpaired) mapping.
	Consumer.Reset();
	EnqueueAnalogNow(Consumer, Axis, UserA, Device, 0.5f);
	Consumer.ProcessQueuedEvents();

	TestEqual(TEXT("The post-remap event dispatches"), Consumer.Analogs.Num(), 1);
	if (Consumer.Analogs.Num() == 1)
	{
		TestTrue(TEXT("Post-remap events resolve to the new mapping"), Consumer.Analogs[0].ResolvedUser == PLATFORMUSERID_NONE);
	}
	return true;
}

// Dispatch follows each event's capture timestamp, not the order producers won the enqueue race:
// the MPSC queue only guarantees per-producer FIFO, and a producer can be preempted between
// stamping an event and enqueueing it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerTimestampOrderTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.DrainDispatchesInTimestampOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerTimestampOrderTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ false);
	const FInputDeviceId Device = MakeDevice(1);
	const FName Axis(TEXT("Gamepad_RightX"));

	// Enqueued out of capture order, as two racing producers would.
	EnqueueKeyDown(Consumer, 30, /*Timestamp*/ 30);
	EnqueueAnalog(Consumer, Axis, Device, 0.10f, /*Timestamp*/ 10);
	EnqueueKeyDown(Consumer, 20, /*Timestamp*/ 20);

	Consumer.ProcessQueuedEvents();

	TestEqual(TEXT("All three events dispatch"), Consumer.Order.Num(), 3);
	if (Consumer.Order.Num() == 3 && Consumer.KeyDowns.Num() == 2)
	{
		TestEqual(TEXT("Timestamp 10 dispatches first (analog)"), Consumer.Order[0], TCHAR('A'));
		TestEqual(TEXT("Timestamp 20 dispatches second"), Consumer.KeyDowns[0], 20);
		TestEqual(TEXT("Timestamp 30 dispatches last"), Consumer.KeyDowns[1], 30);
	}
	return true;
}

// A drain can re-enter itself: HandleInputEvent dispatches into Slate, and an input handler that opens
// a modal window or slow-task dialog pumps FSlateApplication::TickPlatform, which drains this consumer
// again while the outer drain is still iterating its snapshot. Regression guard for the "Array has
// changed during ranged-for iteration" ensure on editor launch / new-asset creation: the nested drain
// used to reset and refill the member scratch buffer the outer drain was iterating, so the outer drain
// went on reading destroyed slots. Every event must dispatch exactly once, with the nested drain's
// events landing ahead of the outer drain's remainder, in both dispatch modes (the coalescing path
// indexes the same buffer).
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerNestedDrainTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.NestedDrainLeavesOuterSnapshotIntact",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerNestedDrainTest::RunTest(const FString& /*Parameters*/)
{
	const bool CoalesceModes[] = { false, true };
	for (const bool bCoalesceAnalog : CoalesceModes)
	{
		FNestedDrainConsumer Consumer(bCoalesceAnalog, /*InNestOnKeyCode*/ 2);
		EnqueueKeyDown(Consumer, 1, /*Timestamp*/ 1);
		EnqueueKeyDown(Consumer, 2, /*Timestamp*/ 2);
		EnqueueKeyDown(Consumer, 3, /*Timestamp*/ 3);

		Consumer.ProcessQueuedEvents();

		const TArray<int32> Expected = { 1, 2, FNestedDrainConsumer::NestedKeyCodeA, FNestedDrainConsumer::NestedKeyCodeB, 3 };
		const FString Actual = FString::JoinBy(Consumer.KeyDowns, TEXT(", "), [](int32 KeyCode) { return FString::FromInt(KeyCode); });
		TestTrue(FString::Printf(TEXT("Outer and nested drains each dispatch their events exactly once with coalescing %s (got: %s)"),
			bCoalesceAnalog ? TEXT("on") : TEXT("off"), *Actual), Consumer.KeyDowns == Expected);
	}
	return true;
}

// The stamp counts every drain, carries the newest event covered, and keeps it across an empty drain.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerDrainStampTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.DrainStamp",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerDrainStampTest::RunTest(const FString& /*Parameters*/)
{
	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ true);
	const FInputDeviceId Device = MakeDevice(1);
	const FName Axis(TEXT("Gamepad_RightX"));

	const FAsyncInputDrainStamp Initial = Consumer.GetLastDrainStamp();
	TestEqual(TEXT("No drain yet"), Initial.DrainSequence, uint64(0));

	EnqueueAnalog(Consumer, Axis, Device, 0.5f, /*Timestamp*/ 30);
	EnqueueAnalog(Consumer, Axis, Device, 1.0f, /*Timestamp*/ 20);
	const uint64 BeforeDrain = FPlatformTime::Cycles64();
	Consumer.ProcessQueuedEvents();
	const uint64 AfterDrain = FPlatformTime::Cycles64();

	const FAsyncInputDrainStamp First = Consumer.GetLastDrainStamp();
	TestEqual(TEXT("First drain counted"), First.DrainSequence, uint64(1));
	TestEqual(TEXT("Newest event of the drain, by timestamp rather than enqueue order"), First.NewestEventCycles, uint64(30));
	TestTrue(TEXT("Drain time is when the drain ran"), First.DrainCycles >= BeforeDrain && First.DrainCycles <= AfterDrain);

	Consumer.ProcessQueuedEvents();
	const FAsyncInputDrainStamp Empty = Consumer.GetLastDrainStamp();
	TestEqual(TEXT("An empty drain still counts"), Empty.DrainSequence, uint64(2));
	TestEqual(TEXT("An empty drain keeps the previous newest event"), Empty.NewestEventCycles, uint64(30));
	TestTrue(TEXT("An empty drain advances the drain time"), Empty.DrainCycles >= First.DrainCycles);

	EnqueueAnalog(Consumer, Axis, Device, 0.0f, /*Timestamp*/ 40);
	Consumer.DiscardQueuedEvents();
	const FAsyncInputDrainStamp Discarded = Consumer.GetLastDrainStamp();
	TestEqual(TEXT("A discard counts as a drain"), Discarded.DrainSequence, uint64(3));
	TestEqual(TEXT("A discard covers its events"), Discarded.NewestEventCycles, uint64(40));

	EnqueueAnalog(Consumer, Axis, Device, 0.25f, /*Timestamp*/ 35);
	Consumer.ProcessQueuedEvents();
	const FAsyncInputDrainStamp Late = Consumer.GetLastDrainStamp();
	TestEqual(TEXT("A late-enqueued older event counts as a drain"), Late.DrainSequence, uint64(4));
	TestEqual(TEXT("A late-enqueued older event does not move the newest event back"), Late.NewestEventCycles, uint64(40));

	// Markers carry real-clock timestamps and must not move the cutoff.
	Consumer.NotifyDeviceMappingChanged(Device, PLATFORMUSERID_NONE, FPlatformUserId(), EInputDeviceConnectionState::Disconnected);
	EnqueueFlush(Consumer, FPlatformTime::Cycles64());
	Consumer.ProcessQueuedEvents();
	const FAsyncInputDrainStamp Markers = Consumer.GetLastDrainStamp();
	TestEqual(TEXT("A drain of markers counts as a drain"), Markers.DrainSequence, uint64(5));
	TestEqual(TEXT("Dispatched markers do not move the newest event"), Markers.NewestEventCycles, uint64(40));

	// A new consumer, so no earlier drain left a value behind.
	FRecordingConsumer DiscardConsumer(/*bInCoalesceAnalog*/ true);
	DiscardConsumer.NotifyDeviceMappingChanged(Device, FPlatformUserId(), PLATFORMUSERID_NONE, EInputDeviceConnectionState::Connected);
	EnqueueFlush(DiscardConsumer, FPlatformTime::Cycles64());
	DiscardConsumer.DiscardQueuedEvents();
	const FAsyncInputDrainStamp DiscardedMarkers = DiscardConsumer.GetLastDrainStamp();
	TestEqual(TEXT("A discard of markers counts as a drain"), DiscardedMarkers.DrainSequence, uint64(1));
	TestEqual(TEXT("Discarded markers do not move the newest event"), DiscardedMarkers.NewestEventCycles, uint64(0));
	return true;
}

// Reads the stamp from another thread while the owner drains. Each drain covers one event whose timestamp
// equals the drain's sequence, so a stamp that mixes two drains shows as NewestEventCycles != DrainSequence.
// A smoke test: it cannot prove that no interleaving tears a read.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerDrainStampConcurrentReadTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.DrainStampConcurrentRead",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerDrainStampConcurrentReadTest::RunTest(const FString& /*Parameters*/)
{
	FAsyncInputConsumer Consumer;
	const FInputDeviceId Device = MakeDevice(1);
	const FName Axis(TEXT("Gamepad_RightX"));
	constexpr uint64 MinDrainCount = 20000;
	constexpr uint64 MinObservedDrainCount = 1000;
	constexpr double TimeoutSeconds = 30.0;

	// Without threads, Async runs the reader inline and it would never see the stop flag.
	if (!FPlatformProcess::SupportsMultithreading())
	{
		return true;
	}

	struct FReaderResult
	{
		uint64 MixedStampCount = 0;
		uint64 BackwardStampCount = 0;
	};

	// Reads that returned a newer drain than the previous read.
	std::atomic<uint64> ObservedDrainCount { 0 };
	std::atomic<bool> bStopReader { false };

	// The reader writes Result and this thread reads it only after Reader.Wait(). The future returns void
	// because a function-local result type makes the Async work item AutoRTFM-disabled, which does not compile.
	FReaderResult Result;
	TFuture<void> Reader = Async(EAsyncExecution::Thread, [&Consumer, &ObservedDrainCount, &bStopReader, &Result]()
	{
		FAsyncInputDrainStamp Previous;
		while (!bStopReader.load(std::memory_order_relaxed))
		{
			const FAsyncInputDrainStamp Stamp = Consumer.GetLastDrainStamp();
			if (Stamp.NewestEventCycles != Stamp.DrainSequence)
			{
				++Result.MixedStampCount;
			}
			if (Stamp.DrainSequence < Previous.DrainSequence || Stamp.DrainCycles < Previous.DrainCycles)
			{
				++Result.BackwardStampCount;
			}
			if (Stamp.DrainSequence > Previous.DrainSequence)
			{
				ObservedDrainCount.fetch_add(1, std::memory_order_relaxed);
			}
			Previous = Stamp;
		}
	});

	// Drain until the reader has seen enough drains. Bounded so a stuck reader fails instead of hanging.
	uint64 DrainCount = 0;
	const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
	while ((DrainCount < MinDrainCount || ObservedDrainCount.load(std::memory_order_relaxed) < MinObservedDrainCount) && FPlatformTime::Seconds() < Deadline)
	{
		++DrainCount;
		EnqueueAnalog(Consumer, Axis, Device, 0.0f, /*Timestamp*/ DrainCount);
		Consumer.ProcessQueuedEvents();
	}
	bStopReader.store(true, std::memory_order_relaxed);
	Reader.Wait();

	TestTrue(TEXT("The owner drained enough times"), DrainCount >= MinDrainCount);
	TestTrue(TEXT("The reader saw enough different drains while the owner drained"), ObservedDrainCount.load(std::memory_order_relaxed) >= MinObservedDrainCount);
	TestEqual(TEXT("Stamps that mix the fields of two drains"), Result.MixedStampCount, uint64(0));
	TestEqual(TEXT("Stamps older than one the reader already saw"), Result.BackwardStampCount, uint64(0));
	TestEqual(TEXT("The last stamp is the last drain"), Consumer.GetLastDrainStamp().DrainSequence, DrainCount);
	return true;
}

// With OS timestamps, the press that wakes a controller happened before its connect was reported, so it carries an
// earlier time than the connect's notify stamp. It must still resolve to the user the connect maps the device to.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerConnectBarrierTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.OSTimestamps.InputAfterConnectResolvesToConnectedUser",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerConnectBarrierTest::RunTest(const FString& /*Parameters*/)
{
	FScopedCVar<bool> EnableOSTimestamps(TEXT("Input.UseOSEventTimestamps"), true);

	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ false);
	const FInputDeviceId Device = MakeDevice(1);
	const FPlatformUserId UserA = FPlatformUserId::CreateFromInternalId(0);
	const FName Axis(TEXT("Gamepad_LeftTriggerAxis"));

	Consumer.ProcessQueuedEvents();
	Consumer.NotifyDeviceMappingChanged(Device, PLATFORMUSERID_NONE, UserA, EInputDeviceConnectionState::Disconnected);
	Consumer.ProcessQueuedEvents();

	const uint64 PressTime = FPlatformTime::Cycles64() - 1000;
	Consumer.NotifyDeviceMappingChanged(Device, UserA, PLATFORMUSERID_NONE, EInputDeviceConnectionState::Connected);
	EnqueueAnalog(Consumer, Axis, Device, 1.0f, PressTime);
	Consumer.ProcessQueuedEvents();

	if (TestEqual(TEXT("The press dispatches"), Consumer.Analogs.Num(), 1))
	{
		TestTrue(TEXT("The press resolves to the connected user despite its earlier timestamp"), Consumer.Analogs[0].ResolvedUser == UserA);
	}
	return true;
}

// Release-before-remap on disconnect still holds with OS timestamps, and input around the remap is still time-sorted.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAsyncInputConsumerDisconnectBarrierTest,
	"System.Runtime.ApplicationCore.AsyncInputConsumer.OSTimestamps.ReleaseBeforeDisconnectKeepsUser",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::ProgramContext | EAutomationTestFlags::EngineFilter)

bool FAsyncInputConsumerDisconnectBarrierTest::RunTest(const FString& /*Parameters*/)
{
	FScopedCVar<bool> EnableOSTimestamps(TEXT("Input.UseOSEventTimestamps"), true);

	FRecordingConsumer Consumer(/*bInCoalesceAnalog*/ false);
	const FInputDeviceId Device = MakeDevice(1);
	const FPlatformUserId UserA = FPlatformUserId::CreateFromInternalId(0);
	const FName Axis(TEXT("Gamepad_LeftTriggerAxis"));

	Consumer.ProcessQueuedEvents();
	Consumer.NotifyDeviceMappingChanged(Device, UserA, PLATFORMUSERID_NONE, EInputDeviceConnectionState::Connected);
	Consumer.ProcessQueuedEvents();

	const uint64 Now = FPlatformTime::Cycles64();
	EnqueueKeyDown(Consumer, /*KeyCode*/ 2, Now - 1000);
	EnqueueKeyDown(Consumer, /*KeyCode*/ 1, Now - 2000);
	EnqueueAnalog(Consumer, Axis, Device, 0.0f, Now - 1500);
	Consumer.NotifyDeviceMappingChanged(Device, PLATFORMUSERID_NONE, UserA, EInputDeviceConnectionState::Disconnected);
	Consumer.ProcessQueuedEvents();

	if (TestEqual(TEXT("The final zero dispatches"), Consumer.Analogs.Num(), 1))
	{
		TestTrue(TEXT("The final zero resolves to the user it was produced for"), Consumer.Analogs[0].ResolvedUser == UserA);
	}
	FString Order;
	for (TCHAR Kind : Consumer.Order)
	{
		Order.AppendChar(Kind);
	}
	TestEqual(TEXT("Events before the remap are still sorted by time"), Order, FString(TEXT("KAK")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
