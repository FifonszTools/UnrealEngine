// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GenericPlatform/GameThreadInputEventConsumer.h"

#include "GenericPlatform/GenericApplicationMessageHandler.h"
#include "GenericPlatform/InputEventTimestamp.h"
#include "Logging/LogMacros.h"
#include "Misc/TVariant.h"

// Per-event dispatch trace for the game-thread drain. Enable with "Log LogGameThreadInput VeryVerbose"
// to see every event handed to Slate, the user it resolved to, and whether Slate handled it.
DEFINE_LOG_CATEGORY_STATIC(LogGameThreadInput, Log, All);

FGameThreadInputEventConsumer::FGameThreadInputEventConsumer(const TSharedRef<FGenericApplicationMessageHandler>& InInnerHandler, bool bInCoalesceAnalogAxis)
	: InnerHandler(InInnerHandler)
{
	bCoalesceAnalogAxisInput = bInCoalesceAnalogAxis;
}

FGameThreadInputEventConsumer::~FGameThreadInputEventConsumer() = default;

const TCHAR* FGameThreadInputEventConsumer::GetConsumerName() const
{
	return TEXT("FGameThreadInputEventConsumer");
}

void FGameThreadInputEventConsumer::HandleInputEvent(const FGenericPlatformInputEvent& InEvent)
{
	// Forward the input events on to the associated inner message handler (Slate) 

	check(IsInGameThread());

	FGenericApplicationMessageHandler& Handler = InnerHandler.Get();

	// The events Slate builds from this replay carry the producer's timestamp, not the drain time.
	FInputEventTimestampScope TimestampScope(InEvent.EventTimestamp);

	::Visit([this, &Handler](const auto& Payload)
	{
		using T = std::decay_t<decltype(Payload)>;

		if constexpr (std::is_same_v<T, FInputEventKeyChar>)
		{
			const bool bHandled = Handler.OnKeyChar(Payload.Character, Payload.bRepeat);
			UE_LOGF(LogGameThreadInput, VeryVerbose, "KeyChar Char: %d bRepeat: %d Handled: %d",
				static_cast<int32>(Payload.Character), Payload.bRepeat ? 1 : 0, bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventKeyDown>)
		{
			const bool bHandled = Handler.OnKeyDown(Payload.KeyCode, Payload.CharacterCode, Payload.bRepeat);
			UE_LOGF(LogGameThreadInput, VeryVerbose, "KeyDown KeyCode: %d bRepeat: %d Handled: %d",
				Payload.KeyCode, Payload.bRepeat ? 1 : 0, bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventKeyUp>)
		{
			const bool bHandled = Handler.OnKeyUp(Payload.KeyCode, Payload.CharacterCode, Payload.bRepeat);
			UE_LOGF(LogGameThreadInput, VeryVerbose, "KeyUp KeyCode: %d bRepeat: %d Handled: %d",
				Payload.KeyCode, Payload.bRepeat ? 1 : 0, bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventMouseDown>)
		{
			bool bHandled = false;
			if (Payload.CursorPos.IsSet())
			{
				bHandled = Handler.OnMouseDown(Payload.Window.Pin(), Payload.Button, Payload.CursorPos.GetValue());
			}
			else
			{
				bHandled = Handler.OnMouseDown(Payload.Window.Pin(), Payload.Button);
			}
			UE_LOGF(LogGameThreadInput, VeryVerbose, "MouseDown Button: %d Handled: %d",
				static_cast<int32>(Payload.Button), bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventMouseUp>)
		{
			bool bHandled = false;
			if (Payload.CursorPos.IsSet())
			{
				bHandled = Handler.OnMouseUp(Payload.Button, Payload.CursorPos.GetValue());
			}
			else
			{
				bHandled = Handler.OnMouseUp(Payload.Button);
			}
			UE_LOGF(LogGameThreadInput, VeryVerbose, "MouseUp Button: %d Handled: %d",
				static_cast<int32>(Payload.Button), bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventMouseDoubleClick>)
		{
			bool bHandled = false;
			if (Payload.CursorPos.IsSet())
			{
				bHandled = Handler.OnMouseDoubleClick(Payload.Window.Pin(), Payload.Button, Payload.CursorPos.GetValue());
			}
			else
			{
				bHandled = Handler.OnMouseDoubleClick(Payload.Window.Pin(), Payload.Button);
			}
			UE_LOGF(LogGameThreadInput, VeryVerbose, "MouseDoubleClick Button: %d Handled: %d",
				static_cast<int32>(Payload.Button), bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventMouseWheel>)
		{
			bool bHandled = false;
			if (Payload.CursorPos.IsSet())
			{
				bHandled = Handler.OnMouseWheel(Payload.Delta, Payload.CursorPos.GetValue());
			}
			else
			{
				bHandled = Handler.OnMouseWheel(Payload.Delta);
			}
			UE_LOGF(LogGameThreadInput, VeryVerbose, "MouseWheel Delta: %.3f Handled: %d",
				Payload.Delta, bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventMouseMove>)
		{
			bool bHandled = false;
			if (Payload.CursorPos.IsSet())
			{
				bHandled = Handler.OnMouseMove(Payload.CursorPos.GetValue());
			}
			else
			{
				bHandled = Handler.OnMouseMove();
			}
			
			UE_LOGF(LogGameThreadInput, VeryVerbose, "MouseMove Handled: %d", bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventRawMouseMove>)
		{
			const bool bHandled = Handler.OnRawMouseMove(Payload.X, Payload.Y);
			UE_LOGF(LogGameThreadInput, VeryVerbose, "RawMouseMove X: %d Y: %d Handled: %d",
				Payload.X, Payload.Y, bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventCursorSet>)
		{
			const bool bHandled = Handler.OnCursorSet();
			UE_LOGF(LogGameThreadInput, VeryVerbose, "CursorSet Handled: %d", bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventControllerAnalog>)
		{
			// Dispatch with the user the producer stamped at send time: it is the user the event was
			// physically produced for, and Slate carries it through routing. Re-resolving against a
			// device-to-user view here would retarget events already in flight when a device remaps
			// (e.g. a disconnecting gamepad's final zero events would retarget to the unpaired user
			// and be dropped).
			const bool bHandled = Handler.OnControllerAnalog(Payload.KeyName, Payload.PlatformUser, Payload.InputDevice, Payload.AnalogValue);
			UE_LOGF(LogGameThreadInput, VeryVerbose, "ControllerAnalog Key: '%ls' Value: %.3f DeviceId: %d User: %d Handled: %d",
				*Payload.KeyName.ToString(), Payload.AnalogValue, Payload.InputDevice.GetId(),
				Payload.PlatformUser.GetInternalId(), bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventControllerButton>)
		{
			bool bHandled = false;
			if (Payload.bPressed)
			{
				bHandled = Handler.OnControllerButtonPressed(Payload.KeyName, Payload.PlatformUser, Payload.InputDevice, Payload.bRepeat);
			}
			else
			{
				bHandled = Handler.OnControllerButtonReleased(Payload.KeyName, Payload.PlatformUser, Payload.InputDevice, Payload.bRepeat);
			}
			UE_LOGF(LogGameThreadInput, VeryVerbose, "ControllerButton Key: '%ls' %s bRepeat: %d DeviceId: %d User: %d Handled: %d",
				*Payload.KeyName.ToString(), Payload.bPressed ? "Pressed" : "Released", Payload.bRepeat ? 1 : 0,
				Payload.InputDevice.GetId(), Payload.PlatformUser.GetInternalId(), bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventBeginGesture>)
		{
			Handler.OnBeginGesture();
			UE_LOGF(LogGameThreadInput, VeryVerbose, "BeginGesture");
		}
		else if constexpr (std::is_same_v<T, FInputEventEndGesture>)
		{
			Handler.OnEndGesture();
			UE_LOGF(LogGameThreadInput, VeryVerbose, "EndGesture");
		}
		else if constexpr (std::is_same_v<T, FInputEventTouchGesture>)
		{
			const bool bHandled = Handler.OnTouchGesture(Payload.GestureType, Payload.Delta, Payload.WheelDelta, Payload.bIsDirectionInvertedFromDevice);
			UE_LOGF(LogGameThreadInput, VeryVerbose, "TouchGesture Type: %d Handled: %d",
				static_cast<int32>(Payload.GestureType), bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventNativeGesture>)
		{
			const FPlatformUserId PlatformUser = Payload.PlatformUser;
			bool bHandled = false;
			switch (Payload.Phase)
			{
			case ENativeGesturePhase::Begin:
				bHandled = Handler.OnNativeGestureBegin(Payload.GestureType, Payload.Delta, Payload.Value, Payload.bIsDirectionInvertedFromDevice, PlatformUser, Payload.InputDevice);
				break;
			case ENativeGesturePhase::Update:
				bHandled = Handler.OnNativeGestureUpdate(Payload.GestureType, Payload.Delta, Payload.Value, Payload.bIsDirectionInvertedFromDevice, PlatformUser, Payload.InputDevice);
				break;
			case ENativeGesturePhase::End:
				bHandled = Handler.OnNativeGestureEnd(Payload.GestureType, Payload.Delta, Payload.Value, Payload.bIsDirectionInvertedFromDevice, PlatformUser, Payload.InputDevice);
				break;
			}
			UE_LOGF(LogGameThreadInput, VeryVerbose, "NativeGesture Type: %d Phase: %d DeviceId: %d User: %d Handled: %d",
				static_cast<int32>(Payload.GestureType), static_cast<int32>(Payload.Phase), Payload.InputDevice.GetId(),
				PlatformUser.GetInternalId(), bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventTouch>)
		{
			const FPlatformUserId PlatformUser = Payload.PlatformUser;
			bool bHandled = false;
			switch (Payload.Phase)
			{
			case ETouchEventPhase::Started:
				bHandled = Handler.OnTouchStarted(Payload.Window.Pin(), Payload.Location, Payload.Force, Payload.TouchIndex, PlatformUser, Payload.InputDevice);
				break;
			case ETouchEventPhase::Moved:
				bHandled = Handler.OnTouchMoved(Payload.Location, Payload.Force, Payload.TouchIndex, PlatformUser, Payload.InputDevice);
				break;
			case ETouchEventPhase::Ended:
				bHandled = Handler.OnTouchEnded(Payload.Location, Payload.TouchIndex, PlatformUser, Payload.InputDevice);
				break;
			case ETouchEventPhase::ForceChanged:
				bHandled = Handler.OnTouchForceChanged(Payload.Location, Payload.Force, Payload.TouchIndex, PlatformUser, Payload.InputDevice);
				break;
			case ETouchEventPhase::FirstMove:
				bHandled = Handler.OnTouchFirstMove(Payload.Location, Payload.Force, Payload.TouchIndex, PlatformUser, Payload.InputDevice);
				break;
			}
			UE_LOGF(LogGameThreadInput, VeryVerbose, "Touch Phase: %d Index: %d DeviceId: %d User: %d Handled: %d",
				static_cast<int32>(Payload.Phase), Payload.TouchIndex, Payload.InputDevice.GetId(),
				PlatformUser.GetInternalId(), bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventMotion>)
		{
			const bool bHandled = Handler.OnMotionDetected(Payload.Tilt, Payload.RotationRate, Payload.Gravity, Payload.Acceleration, Payload.PlatformUser, Payload.InputDevice);
			UE_LOGF(LogGameThreadInput, VeryVerbose, "Motion DeviceId: %d User: %d Handled: %d",
				Payload.InputDevice.GetId(), Payload.PlatformUser.GetInternalId(), bHandled ? 1 : 0);
		}
		else if constexpr (std::is_same_v<T, FInputEventDeviceMappingChange>)
		{
			// There is no message handler function associated with this, its a device mapping change. Do nothing here
		}
		else if constexpr (std::is_same_v<T, FInputEventFlush>)
		{
			// Synthesized for mirror consumers (e.g. a physics-thread player input). The game thread
			// holds the authoritative state the flush originated from, so there is nothing to forward.
			UE_LOGF(LogGameThreadInput, VeryVerbose, "Flush Reason: %ls (not forwarded)", LexToString(Payload.Reason));
		}
		else
		{
			static_assert(sizeof(T) == 0, "FGameThreadInputEventConsumer::HandleInputEvent missing a variant case");
		}
	}, InEvent.Payload);
}