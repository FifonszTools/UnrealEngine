// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "GenericPlatform/GenericApplicationMessageHandler.h"
#include "IInputDevice.h"

#include "Android/AndroidInputInterface.h"

/**
 * Native Android input device. It drains the input that the JNI producers queue on the event thread
 * (the static stacks of FAndroidInputInterface) and dispatches it through the message handler.
 *
 * Dispatch uses both input pump channels:
 *  - SendPlatformInputEvents(): touch, deferred keyboard messages, mouse and native gestures. This is
 *    the Platform lane. It reaches Slate in any modal or focus state, like Windows keyboard and mouse.
 *    Touch, keys and gestures must share a lane: gesture output must stay in order with the touches
 *    that produced it, and virtual-keyboard messages must stay in order with their touches.
 *  - SendControllerEvents(): the gamepad state diff and the motion events. This is the Game lane. The
 *    pump discards it during modal windows and when the app has no focus, like other gamepad sources.
 *
 * FAndroidApplication creates this device and registers it as an external input device.
 */
class FAndroidMessageInputDevice : public IInputDevice
{
public:
	static TSharedRef<FAndroidMessageInputDevice> Create(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler);

	virtual ~FAndroidMessageInputDevice() override = default;

	//~ Begin IInputDevice interface
	virtual void Tick(float DeltaTime) override {}
	virtual void SendControllerEvents() override;
	virtual void SendPlatformInputEvents() override;
	virtual void SetMessageHandler(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler) override;
	virtual bool Exec(UWorld* InWorld, const TCHAR* Cmd, FOutputDevice& Ar) override { return false; }
	virtual void SetChannelValue(int32 ControllerId, FForceFeedbackChannelType ChannelType, float Value) override {}
	virtual void SetChannelValues(int32 ControllerId, const FForceFeedbackValues& Values) override {}

	/**
	 * FAndroidInputInterface owns vibration (the device motor and the controller motors) and updates it
	 * on the game thread. This returns false so that its ForEachInputDevice force-feedback routing does
	 * not treat this device as a feedback sink and silence the motors.
	 */
	virtual bool SupportsForceFeedback(int32 ControllerId) override { return false; }

	virtual EInputDeviceThreadAffinity GetThreadAffinity() const override { return ThreadAffinity; }
	//~ End IInputDevice interface

private:
	explicit FAndroidMessageInputDevice(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler);

	/** A queued touch with its device, user and window resolved, ready to dispatch. */
	struct FResolvedTouch
	{
		TSharedPtr<FGenericWindow> Window;
		FVector2D Position;
		int32 Handle;
		FPlatformUserId UserId;
		FInputDeviceId InputDeviceId;
		TouchType Type;
		uint64 EventCycles;
	};

	/** A queued native gesture with its device and user resolved and its delta converted, ready to dispatch. */
	struct FResolvedGesture
	{
		EGestureEvent GestureType;
		EGesturePhase Phase;
		FVector2D Delta;
		FPlatformUserId UserId;
		FInputDeviceId InputDeviceId;
	};

	/** One message handler call produced by the gamepad state diff. */
	struct FGamepadEvent
	{
		enum class EType : uint8
		{
			Analog,
			ButtonPressed,
			ButtonReleased
		};

		EType Type;
		FGamepadKeyNames::Type Key;
		FPlatformUserId UserId;
		FInputDeviceId InputDeviceId;
		float AnalogValue = 0.0f;
		bool bIsRepeat = false;
	};

	// Resolve/Collect drain the producer stacks under FAndroidInputInterface::TouchInputCriticalSection. Dispatch runs
	// without it, because handlers can run long while the Java UI and event threads wait to queue input under it.
	// All run on the thread that polls the device (see the InputThreadSafe contract in IInputDevice.h).
	void ResolveTouchEvents(TArray<FResolvedTouch>& OutTouches);
	void ResolveGestures(TArray<FResolvedGesture>& OutGestures);
	void CollectGamepadEvents(TArray<FGamepadEvent>& OutEvents);

	void DispatchTouchEvents(TConstArrayView<FResolvedTouch> Touches);
	void DispatchMouseEvents(TConstArrayView<FAndroidInputInterface::MouseData> MouseEvents);
	void DispatchKeyEvents(TConstArrayView<FDeferredAndroidMessage> KeyMessages);
	void DispatchGestures(TConstArrayView<FResolvedGesture> Gestures);
	void DispatchGamepadEvents(TConstArrayView<FGamepadEvent> Events);
	void DispatchMotionEvents(TConstArrayView<FAndroidInputInterface::MotionData> MotionEvents);

	/** A discrete-gesture release that waits until Enhanced Input evaluates the press (see ProcessGestures). */
	struct FPendingGestureRelease
	{
		GestureInput Release;

		/** The first GFrameCounter value at which this release can dispatch. */
		uint64 EarliestDispatchFrame = 0;
	};

	/**
	 * The handler that receives the dispatched events. Only SetMessageHandler changes it, and the input
	 * pipeline calls that with the input thread stopped (the proxy installs before the thread starts and
	 * uninstalls after it joins). A plain assignment is therefore safe.
	 */
	TSharedRef<FGenericApplicationMessageHandler> MessageHandler;

	/** Deferred discrete-gesture releases. Guarded by FAndroidInputInterface::TouchInputCriticalSection. */
	TArray<FPendingGestureRelease> PendingDiscreteGestureReleases;

	/**
	 * Read once from Android.Input.InputThreadSafe in the constructor and never changed. The pump reads
	 * the affinity on every poll from both threads, so a change at run time could poll a frame twice or
	 * not at all.
	 */
	const EInputDeviceThreadAffinity ThreadAffinity;
};
