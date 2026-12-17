// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "InputReplayPlayer.h"

#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/GenericApplication.h"
#include "GenericPlatform/GenericPlatformInputDeviceMapper.h"
#include "GenericPlatform/GenericPlatformInputPump.h"
#include "GenericPlatform/GenericWindow.h"
#include "GenericPlatform/ICursor.h"
#include "HAL/CriticalSection.h"
#include "HAL/InputThread.h"
#include "HAL/PlatformTime.h"
#include "HAL/PlatformTLS.h"
#include "HAL/ThreadManager.h"
#include "IInputDevice.h"
#include "InputReplayLog.h"
#include "InputReplayRecordingMessageHandler.h"
#include "InputReplaySerialization.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeLock.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"
#include "Widgets/SWindow.h"

#include <atomic>

#if WITH_DEV_AUTOMATION_TESTS
namespace UE::InputReplay::Private
{
	using FDevicePollTestObserver = TFunction<void(EInputEventChannel, FName, uint32, uint64)>;
	using FDevicePollTestEventObserver = TFunction<void(const FInputReplayEvent&, uint64, uint64)>;
	using FDevicePollTestAnalogObserver = TFunction<void(FName, float, double, const FString&, bool, bool, uint32, uint64, uint64)>;
	using FDevicePollTestBeforeDispatchObserver = TFunction<void(EInputEventChannel, FName, uint32)>;
	using FTargetWindowTestResolver = TFunction<TSharedPtr<FGenericWindow>()>;
	static FTargetWindowTestResolver GTargetWindowTestResolver;
	static FCriticalSection GDevicePollTestObserverLock;
	static FDevicePollTestObserver GDevicePollTestObserver;
	static FDevicePollTestEventObserver GDevicePollTestEventObserver;
	static FDevicePollTestAnalogObserver GDevicePollTestAnalogObserver;
	static FDevicePollTestBeforeDispatchObserver GDevicePollTestBeforeDispatchObserver;

	void SetDevicePollTestObserver(FDevicePollTestObserver Observer)
	{
		FScopeLock ScopeLock(&GDevicePollTestObserverLock);
		GDevicePollTestObserver = MoveTemp(Observer);
	}

	void SetDevicePollTestEventObserver(FDevicePollTestEventObserver Observer)
	{
		FScopeLock ScopeLock(&GDevicePollTestObserverLock);
		GDevicePollTestEventObserver = MoveTemp(Observer);
	}

	void SetDevicePollTestAnalogObserver(FDevicePollTestAnalogObserver Observer)
	{
		FScopeLock ScopeLock(&GDevicePollTestObserverLock);
		GDevicePollTestAnalogObserver = MoveTemp(Observer);
	}

	void SetDevicePollTestBeforeDispatchObserver(FDevicePollTestBeforeDispatchObserver Observer)
	{
		FScopeLock ScopeLock(&GDevicePollTestObserverLock);
		GDevicePollTestBeforeDispatchObserver = MoveTemp(Observer);
	}

	void SetTargetWindowTestResolver(FTargetWindowTestResolver Resolver)
	{
		check(IsInGameThread());
		GTargetWindowTestResolver = MoveTemp(Resolver);
	}

	static void NotifyDevicePollTestObserver(EInputEventChannel Channel, FName PayloadType)
	{
		FDevicePollTestObserver Observer;
		{
			FScopeLock ScopeLock(&GDevicePollTestObserverLock);
			Observer = GDevicePollTestObserver;
		}
		if (Observer)
		{
			Observer(Channel, PayloadType, FPlatformTLS::GetCurrentThreadId(), FPlatformTime::Cycles64());
		}
	}

	static void NotifyDevicePollTestEventObserver(const FInputReplayEvent& Event, uint64 PollCycles, uint64 HandlerReturnCycles)
	{
		FDevicePollTestEventObserver Observer;
		{
			FScopeLock ScopeLock(&GDevicePollTestObserverLock);
			Observer = GDevicePollTestEventObserver;
		}
		if (Observer)
		{
			Observer(Event, PollCycles, HandlerReturnCycles);
		}
	}

	static void NotifyDevicePollTestAnalogObserver(FName Key, float Value, double ScriptTimeSeconds,
		const FString& ScriptIdentity, bool bHeldRepeat, bool bFinalNeutral, uint32 ThreadId, uint64 PollCycles, uint64 HandlerReturnCycles)
	{
		FDevicePollTestAnalogObserver Observer;
		{
			FScopeLock ScopeLock(&GDevicePollTestObserverLock);
			Observer = GDevicePollTestAnalogObserver;
		}
		if (Observer)
		{
			Observer(Key, Value, ScriptTimeSeconds, ScriptIdentity, bHeldRepeat, bFinalNeutral, ThreadId, PollCycles, HandlerReturnCycles);
		}
	}

	static void NotifyDevicePollTestBeforeDispatchObserver(EInputEventChannel Channel, FName PayloadType)
	{
		FDevicePollTestBeforeDispatchObserver Observer;
		{
			FScopeLock ScopeLock(&GDevicePollTestObserverLock);
			Observer = GDevicePollTestBeforeDispatchObserver;
		}
		if (Observer)
		{
			Observer(Channel, PayloadType, FPlatformTLS::GetCurrentThreadId());
		}
	}
}
#endif

/**
 * Polls separate Platform and Game streams against one playback clock. Each event enters the pipeline on the next poll.
 * The pump polls Platform before Game, so each channel keeps its recorded order. Game analog values remain held per poll.
 *
 * Playback state uses Lock. The poller copies each event and updates held state before it calls the message handler.
 * It releases Lock before each callback so a callback can stop or restart playback safely.
 */
class FInputReplayPollDevice final : public IInputDevice
{
public:
	/** Key name, platform user id, input device id. */
	using FHeldKey = TTuple<FName, int32, int32>;

	explicit FInputReplayPollDevice(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler)
		: MessageHandler(InMessageHandler)
	{
	}

	/** Starts both channel streams against the same playback clock. */
	void Start(TArray<FInputReplayEvent>&& InPlatformEvents, TArray<FInputReplayEvent>&& InGameEvents, uint64 InStartCycles,
		double InTimeScale, FString InScriptIdentity)
	{
		FScopeLock ScopeLock(&Lock);
		++Generation;
		PlatformEvents = MoveTemp(InPlatformEvents);
		GameEvents = MoveTemp(InGameEvents);
		NextPlatformEventIndex = 0;
		NextGameEventIndex = 0;
		StartCycles = InStartCycles;
		TimeScale = InTimeScale;
		ScriptIdentity = MoveTemp(InScriptIdentity);
		bActive = !PlatformEvents.IsEmpty() || !GameEvents.IsEmpty();
		bFinished.store(!bActive, std::memory_order_release);
	}

	/** The game thread joins other polls before this call. Finish all releases before a restart. */
	void Stop()
	{
		check(IsInGameThread());
		uint64 StopGeneration;
		{
			FScopeLock ScopeLock(&Lock);
			if (!bActive)
			{
				return;
			}
			bActive = false;
			StopGeneration = ++Generation;
		}
		Finish(StopGeneration, FPlatformTime::Cycles64());
	}

	bool IsFinished() const
	{
		return bFinished.load(std::memory_order_acquire);
	}

	bool IsDispatchingReleases()
	{
		FScopeLock ScopeLock(&Lock);
		return ActiveReleaseDispatches > 0;
	}

	void SetTargetWindow(const TSharedPtr<FGenericWindow>& Window)
	{
		check(IsInGameThread());
		FScopeLock ScopeLock(&Lock);
		TargetWindow = Window;
	}

#if WITH_DEV_AUTOMATION_TESTS
	void PollAt(EInputEventChannel Channel, double ScriptTime)
	{
		TGuardValue<TOptional<double>> Override(TestScriptTime, TOptional<double>(ScriptTime));
		PollChannel(Channel);
	}
#endif

	//~ Begin IInputDevice interface
	virtual void Tick(float DeltaTime) override
	{
	}

	virtual void SendPlatformInputEvents() override
	{
		PollChannel(EInputEventChannel::Platform);
	}

	virtual void SendControllerEvents() override
	{
		PollChannel(EInputEventChannel::Game);
	}

	virtual EInputDeviceThreadAffinity GetThreadAffinity() const override
	{
		return EInputDeviceThreadAffinity::InputThreadSafe;
	}

	virtual void SetMessageHandler(const TSharedRef<FGenericApplicationMessageHandler>& InMessageHandler) override
	{
		FScopeLock ScopeLock(&Lock);
		MessageHandler = InMessageHandler;
	}

	virtual bool Exec(UWorld* InWorld, const TCHAR* Cmd, FOutputDevice& Ar) override
	{
		return false;
	}

	virtual void SetChannelValue(int32 ControllerId, FForceFeedbackChannelType ChannelType, float Value) override
	{
	}

	virtual void SetChannelValues(int32 ControllerId, const FForceFeedbackValues& Values) override
	{
	}

	virtual bool SupportsForceFeedback(int32 ControllerId) override
	{
		return false;
	}
	//~ End IInputDevice interface

private:
	static FString GetPollingThreadName()
	{
		return IsInGameThread() ? FString(TEXT("GameThread")) : FThreadManager::GetThreadName(FPlatformTLS::GetCurrentThreadId());
	}

	struct FHeldAnalogState
	{
		float Value = 0.0f;
		double ScriptTimeSeconds = 0.0;
	};

	/** Frees both channel streams after sampling ends. Call this under Lock. */
	void FreeEvents()
	{
		PlatformEvents.Empty();
		GameEvents.Empty();
		NextPlatformEventIndex = 0;
		NextGameEventIndex = 0;
	}

	struct FScopedReleaseDispatch
	{
		explicit FScopedReleaseDispatch(FInputReplayPollDevice& InDevice)
			: Device(InDevice)
		{
			FScopeLock ScopeLock(&Device.Lock);
			++Device.ActiveReleaseDispatches;
		}

		~FScopedReleaseDispatch()
		{
			FScopeLock ScopeLock(&Device.Lock);
			check(Device.ActiveReleaseDispatches > 0);
			--Device.ActiveReleaseDispatches;
		}

		FInputReplayPollDevice& Device;
	};

	/** Remove only the input for the next callback. A nested stop must still find all other held inputs. */
	void DispatchHeldReleases(uint64 ExpectedGeneration, uint64 PollCycles)
	{
		FScopedReleaseDispatch ReleaseDispatch(*this);
		FInputReplayInjectionScope InjectionScope;
		for (;;)
		{
			FInputReplayEvent Release;
			TSharedPtr<FGenericApplicationMessageHandler> Handler;
			TOptional<TPair<FHeldKey, FHeldAnalogState>> Neutral;
			{
				FScopeLock ScopeLock(&Lock);
				if (Generation != ExpectedGeneration)
				{
					return;
				}
				Handler = MessageHandler;
				if (!HeldKeys.IsEmpty())
				{
					auto Key = HeldKeys.CreateIterator();
					Release.Payload.Set<FInputEventKeyUp>(FInputEventKeyUp{ Key.Key(), Key.Value(), false });
					Key.RemoveCurrent();
				}
				else if (!HeldMouseButtons.IsEmpty())
				{
					auto Button = HeldMouseButtons.CreateIterator();
					FInputEventMouseUp Up;
					Up.Button = static_cast<EMouseButtons::Type>(*Button);
					Release.Payload.Set<FInputEventMouseUp>(Up);
					Button.RemoveCurrent();
				}
				else if (!HeldControllerButtons.IsEmpty())
				{
					auto Button = HeldControllerButtons.CreateIterator();
					FInputEventControllerButton Up;
					Up.KeyName = (*Button).Get<0>();
					Up.PlatformUser = FPlatformUserId::CreateFromInternalId((*Button).Get<1>());
					Up.InputDevice = FInputDeviceId::CreateFromInternalId((*Button).Get<2>());
					Release.Channel = EInputEventChannel::Game;
					Release.Payload.Set<FInputEventControllerButton>(Up);
					Button.RemoveCurrent();
				}
				else if (!HeldAnalog.IsEmpty())
				{
					auto Axis = HeldAnalog.CreateIterator();
					Neutral.Emplace(Axis.Key(), Axis.Value());
					Axis.RemoveCurrent();
				}
				else
				{
					return;
				}
			}

			if (Neutral.IsSet())
			{
				FGenericPlatformInputPump::FScopedInputChannel ChannelScope(EInputEventChannel::Game);
				DispatchAnalog(Neutral->Key, 0.0f, Neutral->Value.ScriptTimeSeconds, PollCycles, false, true, Handler.ToSharedRef(), ScriptIdentity);
			}
			else
			{
				DispatchPolledEvent(Release, Handler.ToSharedRef(), nullptr);
			}
		}
	}

	void Finish(uint64 ExpectedGeneration, uint64 PollCycles)
	{
		DispatchHeldReleases(ExpectedGeneration, PollCycles);
		FScopeLock ScopeLock(&Lock);
		if (Generation == ExpectedGeneration)
		{
			bActive = false;
			TargetWindow.Reset();
			FreeEvents();
			bFinished.store(true, std::memory_order_release);
		}
	}

	/** Records held state before a callback can stop or restart playback. Call this under Lock. */
	void UpdateHeldState(const FInputReplayEvent& Event)
	{
		if (const FInputEventKeyDown* KeyDown = Event.Payload.TryGet<FInputEventKeyDown>())
		{
			HeldKeys.Add(KeyDown->KeyCode, KeyDown->CharacterCode);
		}
		else if (const FInputEventKeyUp* KeyUp = Event.Payload.TryGet<FInputEventKeyUp>())
		{
			HeldKeys.Remove(KeyUp->KeyCode);
		}
		else if (const FInputEventMouseDown* MouseDown = Event.Payload.TryGet<FInputEventMouseDown>())
		{
			HeldMouseButtons.Add(static_cast<int32>(MouseDown->Button));
		}
		else if (const FInputEventMouseDoubleClick* DoubleClick = Event.Payload.TryGet<FInputEventMouseDoubleClick>())
		{
			HeldMouseButtons.Add(static_cast<int32>(DoubleClick->Button));
		}
		else if (const FInputEventMouseUp* MouseUp = Event.Payload.TryGet<FInputEventMouseUp>())
		{
			HeldMouseButtons.Remove(static_cast<int32>(MouseUp->Button));
		}
		else if (const FInputEventControllerAnalog* Analog = Event.Payload.TryGet<FInputEventControllerAnalog>())
		{
			HeldAnalog.Add(MakeTuple(Analog->KeyName, Analog->PlatformUser.GetInternalId(), Analog->InputDevice.GetId()),
				FHeldAnalogState{ Analog->AnalogValue, Event.TimeSeconds });
		}
		else if (const FInputEventControllerButton* ControllerButton = Event.Payload.TryGet<FInputEventControllerButton>())
		{
			const FHeldKey ButtonKey = MakeTuple(ControllerButton->KeyName, ControllerButton->PlatformUser.GetInternalId(), ControllerButton->InputDevice.GetId());
			if (ControllerButton->bPressed)
			{
				HeldControllerButtons.Add(ButtonKey);
			}
			else
			{
				HeldControllerButtons.Remove(ButtonKey);
			}
		}
	}

	/** Dispatches one copied event without a replay lock. */
	void DispatchPolledEvent(const FInputReplayEvent& Event, const TSharedRef<FGenericApplicationMessageHandler>& Handler,
		const TSharedPtr<FGenericWindow>& InTargetWindow)
	{
		FInputReplayInjectionScope InjectionScope;
		FGenericPlatformInputPump::FScopedInputChannel ChannelScope(Event.Channel);

		if (const FInputEventKeyChar* KeyChar = Event.Payload.TryGet<FInputEventKeyChar>())
		{
			Handler->OnKeyChar(KeyChar->Character, KeyChar->bRepeat);
		}
		else if (const FInputEventKeyDown* KeyDown = Event.Payload.TryGet<FInputEventKeyDown>())
		{
			Handler->OnKeyDown(KeyDown->KeyCode, KeyDown->CharacterCode, KeyDown->bRepeat);
		}
		else if (const FInputEventKeyUp* KeyUp = Event.Payload.TryGet<FInputEventKeyUp>())
		{
			Handler->OnKeyUp(KeyUp->KeyCode, KeyUp->CharacterCode, KeyUp->bRepeat);
		}
		else if (const FInputEventRawMouseMove* RawMove = Event.Payload.TryGet<FInputEventRawMouseMove>())
		{
			Handler->OnRawMouseMove(RawMove->X, RawMove->Y);
		}
		else if (const FInputEventMouseDown* MouseDown = Event.Payload.TryGet<FInputEventMouseDown>())
		{
			if (MouseDown->CursorPos.IsSet())
			{
				Handler->OnMouseDown(InTargetWindow, MouseDown->Button, MouseDown->CursorPos.GetValue());
			}
			else
			{
				Handler->OnMouseDown(InTargetWindow, MouseDown->Button);
			}
		}
		else if (const FInputEventMouseUp* MouseUp = Event.Payload.TryGet<FInputEventMouseUp>())
		{
			if (MouseUp->CursorPos.IsSet())
			{
				Handler->OnMouseUp(MouseUp->Button, MouseUp->CursorPos.GetValue());
			}
			else
			{
				Handler->OnMouseUp(MouseUp->Button);
			}
		}
		else if (const FInputEventMouseDoubleClick* DoubleClick = Event.Payload.TryGet<FInputEventMouseDoubleClick>())
		{
			if (DoubleClick->CursorPos.IsSet())
			{
				Handler->OnMouseDoubleClick(InTargetWindow, DoubleClick->Button, DoubleClick->CursorPos.GetValue());
			}
			else
			{
				Handler->OnMouseDoubleClick(InTargetWindow, DoubleClick->Button);
			}
		}
		else if (const FInputEventMouseWheel* MouseWheel = Event.Payload.TryGet<FInputEventMouseWheel>())
		{
			if (MouseWheel->CursorPos.IsSet())
			{
				Handler->OnMouseWheel(MouseWheel->Delta, MouseWheel->CursorPos.GetValue());
			}
			else
			{
				Handler->OnMouseWheel(MouseWheel->Delta);
			}
		}
		else if (const FInputEventControllerButton* ControllerButton = Event.Payload.TryGet<FInputEventControllerButton>())
		{
			if (ControllerButton->bPressed)
			{
				Handler->OnControllerButtonPressed(ControllerButton->KeyName, ControllerButton->PlatformUser, ControllerButton->InputDevice, ControllerButton->bRepeat);
			}
			else
			{
				Handler->OnControllerButtonReleased(ControllerButton->KeyName, ControllerButton->PlatformUser, ControllerButton->InputDevice, ControllerButton->bRepeat);
			}
		}
		else if (const FInputEventMotion* Motion = Event.Payload.TryGet<FInputEventMotion>())
		{
			Handler->OnMotionDetected(Motion->Tilt, Motion->RotationRate, Motion->Gravity, Motion->Acceleration, Motion->PlatformUser, Motion->InputDevice);
		}
	}

	void DispatchAnalog(const FHeldKey& Key, float Value, double ScriptTimeSeconds, uint64 PollCycles,
		bool bHeldRepeat, bool bFinalNeutral, const TSharedRef<FGenericApplicationMessageHandler>& Handler, FString SampleIdentity)
	{
		Handler->OnControllerAnalog(Key.Get<0>(), FPlatformUserId::CreateFromInternalId(Key.Get<1>()),
			FInputDeviceId::CreateFromInternalId(Key.Get<2>()), Value);
		const uint64 HandlerReturnCycles = FPlatformTime::Cycles64();
		UE_LOGF(LogInputReplay, Log,
			"Analog callback returned: script identity '%ls', script time %.6f s, poll cycles %llu, handler return cycles %llu. The sample has thread identifier %u, channel Game, key %ls, value %.6f, delivery %ls.",
			*SampleIdentity, ScriptTimeSeconds, PollCycles, HandlerReturnCycles, FPlatformTLS::GetCurrentThreadId(),
			*Key.Get<0>().ToString(), Value, bFinalNeutral ? TEXT("FinalNeutral") : bHeldRepeat ? TEXT("HeldRepeat") : TEXT("Sample"));
#if WITH_DEV_AUTOMATION_TESTS
		UE::InputReplay::Private::NotifyDevicePollTestAnalogObserver(Key.Get<0>(), Value, ScriptTimeSeconds, SampleIdentity,
			bHeldRepeat, bFinalNeutral, FPlatformTLS::GetCurrentThreadId(), PollCycles, HandlerReturnCycles);
#endif
	}

	/** Returns a short payload name for poll evidence. */
	static const TCHAR* GetPayloadTypeName(const FInputReplayEvent& Event)
	{
		if (Event.Payload.IsType<FInputEventKeyChar>())
		{
			return TEXT("KeyChar");
		}
		if (Event.Payload.IsType<FInputEventKeyDown>())
		{
			return TEXT("KeyDown");
		}
		if (Event.Payload.IsType<FInputEventKeyUp>())
		{
			return TEXT("KeyUp");
		}
		if (Event.Payload.IsType<FInputEventRawMouseMove>())
		{
			return TEXT("RawMouseMove");
		}
		if (Event.Payload.IsType<FInputEventMouseDown>())
		{
			return TEXT("MouseDown");
		}
		if (Event.Payload.IsType<FInputEventMouseUp>())
		{
			return TEXT("MouseUp");
		}
		if (Event.Payload.IsType<FInputEventMouseDoubleClick>())
		{
			return TEXT("MouseDoubleClick");
		}
		if (Event.Payload.IsType<FInputEventMouseWheel>())
		{
			return TEXT("MouseWheel");
		}
		if (Event.Payload.IsType<FInputEventControllerAnalog>())
		{
			return TEXT("ControllerAnalog");
		}
		if (Event.Payload.IsType<FInputEventControllerButton>())
		{
			return TEXT("ControllerButton");
		}
		if (Event.Payload.IsType<FInputEventMotion>())
		{
			return TEXT("Motion");
		}
		return TEXT("Other");
	}

	/** Writes timing metadata for each sampled replay event. */
	void LogSampledEvent(const FInputReplayEvent& Event, uint64 PollCycles) const
	{
		const TCHAR* ChannelName = Event.Channel == EInputEventChannel::Platform ? TEXT("Platform") : TEXT("Game");
		UE_LOGF(LogInputReplay, Log, "Device poll sample: script time %.6f s, poll cycles %llu, polling thread %ls, thread identifier %u, channel %ls, payload %ls.",
			Event.TimeSeconds, PollCycles, *GetPollingThreadName(), FPlatformTLS::GetCurrentThreadId(), ChannelName, GetPayloadTypeName(Event));
	}

	/** One poll uses one clock sample. Each callback can stop or replace the current playback. */
	void PollChannel(EInputEventChannel Channel)
	{
		FInputReplayInjectionScope InjectionScope;
		uint64 PollCycles;
		uint64 PollGeneration;
		double PlaybackTimeAtPoll;
		{
			FScopeLock ScopeLock(&Lock);
			if (!bActive || ActiveReleaseDispatches > 0)
			{
				return;
			}
			PollCycles = FPlatformTime::Cycles64();
			PollGeneration = Generation;
			PlaybackTimeAtPoll = FPlatformTime::ToSeconds64(PollCycles - StartCycles) * TimeScale;
#if WITH_DEV_AUTOMATION_TESTS
			if (TestScriptTime.IsSet())
			{
				PlaybackTimeAtPoll = TestScriptTime.GetValue();
				UE_LOGF(LogInputReplay, Log, "The test simulates script time %.6f s for poll cycles %llu.", PlaybackTimeAtPoll, PollCycles);
			}
#endif
		}

		TSet<FHeldKey> UpdatedAnalogKeysThisPoll;
		TArray<TPair<FHeldKey, FHeldAnalogState>> AnalogValues;
		for (;;)
		{
			FInputReplayEvent EventCopy;
			TSharedPtr<FGenericApplicationMessageHandler> Handler;
			TSharedPtr<FGenericWindow> Window;
			{
				FScopeLock ScopeLock(&Lock);
				if (Generation != PollGeneration || !bActive)
				{
					return;
				}
				const TArray<FInputReplayEvent>& ChannelEvents = Channel == EInputEventChannel::Platform ? PlatformEvents : GameEvents;
				int32& NextEventIndex = Channel == EInputEventChannel::Platform ? NextPlatformEventIndex : NextGameEventIndex;
				if (NextEventIndex >= ChannelEvents.Num() || ChannelEvents[NextEventIndex].TimeSeconds > PlaybackTimeAtPoll)
				{
					if (Channel == EInputEventChannel::Game)
					{
						for (const TPair<FHeldKey, FHeldAnalogState>& Axis : HeldAnalog)
						{
							AnalogValues.Add(Axis);
						}
					}
					break;
				}

				Handler = MessageHandler;
				EventCopy = ChannelEvents[NextEventIndex++];
				if (EventCopy.bHadWindow)
				{
					Window = TargetWindow.Pin();
				}
				UpdateHeldState(EventCopy);
			}

			LogSampledEvent(EventCopy, PollCycles);
			if (const FInputEventControllerAnalog* Analog = EventCopy.Payload.TryGet<FInputEventControllerAnalog>())
			{
				UpdatedAnalogKeysThisPoll.Add(MakeTuple(Analog->KeyName, Analog->PlatformUser.GetInternalId(), Analog->InputDevice.GetId()));
				continue;
			}
#if WITH_DEV_AUTOMATION_TESTS
			UE::InputReplay::Private::NotifyDevicePollTestBeforeDispatchObserver(EventCopy.Channel, FName(GetPayloadTypeName(EventCopy)));
#endif
			DispatchPolledEvent(EventCopy, Handler.ToSharedRef(), Window);
			const uint64 HandlerReturnCycles = FPlatformTime::Cycles64();
#if WITH_DEV_AUTOMATION_TESTS
			UE::InputReplay::Private::NotifyDevicePollTestEventObserver(EventCopy, PollCycles, HandlerReturnCycles);
			UE::InputReplay::Private::NotifyDevicePollTestObserver(EventCopy.Channel, FName(GetPayloadTypeName(EventCopy)));
#endif
			UE_LOGF(LogInputReplay, Log, "Device poll handler returned: script time %.6f s, poll cycles %llu, handler return cycles %llu, thread identifier %u, channel %ls, payload %ls.",
				EventCopy.TimeSeconds, PollCycles, HandlerReturnCycles, FPlatformTLS::GetCurrentThreadId(), EventCopy.Channel == EInputEventChannel::Platform ? TEXT("Platform") : TEXT("Game"), GetPayloadTypeName(EventCopy));
		}

		// Each axis sends its last level once per Game poll, after all due button events.
		for (const TPair<FHeldKey, FHeldAnalogState>& Axis : AnalogValues)
		{
			TSharedPtr<FGenericApplicationMessageHandler> Handler;
			{
				FScopeLock ScopeLock(&Lock);
				if (Generation != PollGeneration || !bActive)
				{
					return;
				}
				Handler = MessageHandler;
			}
			FGenericPlatformInputPump::FScopedInputChannel ChannelScope(EInputEventChannel::Game);
			DispatchAnalog(Axis.Key, Axis.Value.Value, Axis.Value.ScriptTimeSeconds, PollCycles,
				!UpdatedAnalogKeysThisPoll.Contains(Axis.Key), false, Handler.ToSharedRef(), ScriptIdentity);
		}

		{
			FScopeLock ScopeLock(&Lock);
			if (Generation != PollGeneration || !bActive || NextPlatformEventIndex < PlatformEvents.Num() || NextGameEventIndex < GameEvents.Num())
			{
				return;
			}
		}
		Finish(PollGeneration, PollCycles);
	}

	FCriticalSection Lock;
	TSharedRef<FGenericApplicationMessageHandler> MessageHandler;
	TArray<FInputReplayEvent> PlatformEvents;
	TArray<FInputReplayEvent> GameEvents;
	int32 NextPlatformEventIndex = 0;
	int32 NextGameEventIndex = 0;
	uint64 StartCycles = 0;
	uint64 Generation = 0;
	double TimeScale = 1.0;
	bool bActive = false;
	TWeakPtr<FGenericWindow> TargetWindow;
	int32 ActiveReleaseDispatches = 0;
#if WITH_DEV_AUTOMATION_TESTS
	TOptional<double> TestScriptTime;
#endif
	TMap<int32, uint32> HeldKeys;
	TSet<int32> HeldMouseButtons;
	TSet<FHeldKey> HeldControllerButtons;
	TMap<FHeldKey, FHeldAnalogState> HeldAnalog;
	FString ScriptIdentity;
	std::atomic<bool> bFinished { true };
};

#if WITH_DEV_AUTOMATION_TESTS
namespace UE::InputReplay::Private
{
	bool RunDevicePollSynchronousStopTest(TArray<bool>& OutEdges)
	{
		class FReentrantHandler final : public FGenericApplicationMessageHandler
		{
		public:
			FInputReplayPollDevice* Device = nullptr;
			TArray<bool> Edges;

			virtual bool OnControllerButtonPressed(FGamepadKeyNames::Type KeyName, FPlatformUserId PlatformUserId,
				FInputDeviceId InputDeviceId, bool IsRepeat) override
			{
				Edges.Add(true);
				Device->Stop();
				return false;
			}

			virtual bool OnControllerButtonReleased(FGamepadKeyNames::Type KeyName, FPlatformUserId PlatformUserId,
				FInputDeviceId InputDeviceId, bool IsRepeat) override
			{
				Edges.Add(false);
				return false;
			}
		};

		TSharedRef<FReentrantHandler> Handler = MakeShared<FReentrantHandler>();
		FInputReplayPollDevice Device(Handler);
		Handler->Device = &Device;
		TArray<FInputReplayEvent> GameEvents;
		FInputReplayEvent First = FInputReplayEvent();
		First.TimeSeconds = 0.0;
		First.Channel = EInputEventChannel::Game;
		FInputEventControllerButton FirstButton;
		FirstButton.KeyName = FGamepadKeyNames::FaceButtonBottom;
		FirstButton.bPressed = true;
		First.Payload.Set<FInputEventControllerButton>(FirstButton);
		GameEvents.Add(MoveTemp(First));
		FInputReplayEvent Stale = FInputReplayEvent();
		Stale.TimeSeconds = 0.0;
		Stale.Channel = EInputEventChannel::Game;
		FInputEventControllerButton StaleButton;
		StaleButton.KeyName = FGamepadKeyNames::FaceButtonRight;
		StaleButton.bPressed = true;
		Stale.Payload.Set<FInputEventControllerButton>(StaleButton);
		GameEvents.Add(MoveTemp(Stale));
		Device.Start({}, MoveTemp(GameEvents), FPlatformTime::Cycles64(), 1.0, TEXT("SynchronousStopTest"));
		Device.SendControllerEvents();
		Device.SendControllerEvents();
		Device.SendControllerEvents();
		OutEdges = MoveTemp(Handler->Edges);
		return Device.IsFinished();
	}
}
#endif

FInputReplayPlayer::~FInputReplayPlayer()
{
	Stop();
}

bool FInputReplayPlayer::CanLoadOrStart(FString& OutError) const
{
	if (bPlaying || bDispatching || (PollDevice.IsValid() && PollDevice->IsDispatchingReleases()))
	{
		OutError = TEXT("Wait for playback and its release callbacks to finish.");
		return false;
	}
	return true;
}

bool FInputReplayPlayer::LoadFile(const FString& InFilePath, const FPlaybackOptions& InOptions, FString& OutError)
{
	check(IsInGameThread());

	if (!CanLoadOrStart(OutError))
	{
		return false;
	}

	TArray<FString> Lines;
	if (!FFileHelper::LoadFileToStringArray(Lines, *InFilePath))
	{
		OutError = FString::Printf(TEXT("Could not read '%s'."), *InFilePath);
		return false;
	}

	return LoadFromLines(Lines, InFilePath, InOptions, OutError);
}

bool FInputReplayPlayer::LoadFromContent(const FString& Content, const FString& SourceLabel, const FPlaybackOptions& InOptions, FString& OutError)
{
	check(IsInGameThread());

	if (!CanLoadOrStart(OutError))
	{
		return false;
	}

	TArray<FString> Lines;
	Content.ParseIntoArrayLines(Lines, /*CullEmpty*/ false);
	return LoadFromLines(Lines, SourceLabel, InOptions, OutError);
}

bool FInputReplayPlayer::LoadFromLines(const TArray<FString>& Lines, const FString& SourceLabel, const FPlaybackOptions& InOptions, FString& OutError)
{
	Events.Reset();
	Header = FInputReplayFileHeader();

	bool bParsedHeader = false;
	int32 MalformedLines = 0;
	for (const FString& Line : Lines)
	{
		if (Line.TrimStartAndEnd().IsEmpty())
		{
			continue;
		}

		if (!bParsedHeader && UE::InputReplay::TryParseHeaderLine(Line, Header))
		{
			bParsedHeader = true;
			continue;
		}

		FInputReplayEvent Event;
		if (UE::InputReplay::TryParseEventLine(Line, Event))
		{
			Events.Add(MoveTemp(Event));
		}
		else
		{
			// A truncated final line is expected in crash captures; anything else
			// is counted and reported below rather than aborting the load.
			++MalformedLines;
		}
	}

	if (Events.IsEmpty())
	{
		OutError = FString::Printf(TEXT("'%s' contains no parsable input events."), *SourceLabel);
		return false;
	}

	if (MalformedLines > 0)
	{
		UE_LOGF(LogInputReplay, Warning, "Skipped %d malformed line(s) in '%ls'.", MalformedLines, *SourceLabel);
	}

	// The recorder appends in drain order, which can interleave the two channel
	// streams slightly out of timestamp order; playback wants one timeline.
	Events.StableSort([](const FInputReplayEvent& A, const FInputReplayEvent& B)
	{
		return A.TimeSeconds < B.TimeSeconds;
	});

	FilePath = SourceLabel;
	Options = InOptions;
	Options.TimeScale = FMath::Max(Options.TimeScale, UE_KINDA_SMALL_NUMBER);
	Options.DevicePollMode = FMath::Clamp(Options.DevicePollMode, 0, 2);
	bUseGameThreadForKeyboardMouse = false;
	if (Options.DevicePollMode == 2)
	{
		for (const FInputReplayEvent& Event : Events)
		{
			if (RequiresGameThreadForKeyboardMouse(Event))
			{
				bUseGameThreadForKeyboardMouse = true;
				UE_LOGF(LogInputReplay, Log, "Mode 2 uses game-thread playback for the full keyboard and mouse sequence because one event needs a live cursor change.");
				break;
			}
		}
	}
	NextEventIndex = 0;
	DispatchedCount = 0;
	return true;
}

bool FInputReplayPlayer::StartLoaded(FString& OutError)
{
	check(IsInGameThread());

	if (!CanLoadOrStart(OutError))
	{
		return false;
	}

	if (Events.IsEmpty())
	{
		OutError = TEXT("No recording loaded.");
		return false;
	}

	if (!FGenericPlatformInputPump::Get().GetApplication().IsValid())
	{
		OutError = TEXT("No platform application registered (headless process?).");
		return false;
	}

	// A release callback can request a stop just before the previous playback ends.
	bStopRequested = false;
	NextEventIndex = 0;
	DispatchedCount = 0;
	StartCycles = FPlatformTime::Cycles64();

	if (Options.DevicePollMode != 0 && !StartDevicePlayback(OutError))
	{
		return false;
	}

	bPlaying = true;

	const FString DevicePollSuffix = Options.DevicePollMode == 0
		? FString()
		: FString::Printf(TEXT(", device-poll mode %d"), Options.DevicePollMode);
	UE_LOGF(LogInputReplay, Log, "Playing back %d input events from '%ls' (%.2fs span, x%.2f)%ls%ls.",
		Events.Num(), *FilePath, Events.Last().TimeSeconds, Options.TimeScale, Options.bLoop ? TEXT(", looping") : TEXT(""), *DevicePollSuffix);
	return true;
}

bool FInputReplayPlayer::RequiresGameThreadForKeyboardMouse(const FInputReplayEvent& Event) const
{
	if (Event.Channel != EInputEventChannel::Platform)
	{
		return false;
	}

	if (Event.Payload.IsType<FInputEventMouseMove>() || Event.Payload.IsType<FInputEventCursorSet>())
	{
		return true;
	}

	if (const FInputEventMouseDown* MouseDown = Event.Payload.TryGet<FInputEventMouseDown>())
	{
		return MouseDown->CursorPos.IsSet() || Event.CursorSnapshot.IsSet();
	}
	if (const FInputEventMouseUp* MouseUp = Event.Payload.TryGet<FInputEventMouseUp>())
	{
		return MouseUp->CursorPos.IsSet() || Event.CursorSnapshot.IsSet();
	}
	if (const FInputEventMouseDoubleClick* DoubleClick = Event.Payload.TryGet<FInputEventMouseDoubleClick>())
	{
		return DoubleClick->CursorPos.IsSet() || Event.CursorSnapshot.IsSet();
	}
	if (const FInputEventMouseWheel* MouseWheel = Event.Payload.TryGet<FInputEventMouseWheel>())
	{
		return MouseWheel->CursorPos.IsSet() || Event.CursorSnapshot.IsSet();
	}
	return false;
}

bool FInputReplayPlayer::IsDevicePollEvent(const FInputReplayEvent& Event) const
{
	if (Options.DevicePollMode == 0)
	{
		return false;
	}

	if (Event.Channel == EInputEventChannel::Game)
	{
		return Event.Payload.IsType<FInputEventControllerAnalog>() || Event.Payload.IsType<FInputEventControllerButton>() || Event.Payload.IsType<FInputEventMotion>();
	}

	if (Options.DevicePollMode != 2 || bUseGameThreadForKeyboardMouse)
	{
		return false;
	}

	return Event.Payload.IsType<FInputEventKeyChar>()
		|| Event.Payload.IsType<FInputEventKeyDown>()
		|| Event.Payload.IsType<FInputEventKeyUp>()
		|| Event.Payload.IsType<FInputEventRawMouseMove>()
		|| Event.Payload.IsType<FInputEventMouseDown>()
		|| Event.Payload.IsType<FInputEventMouseUp>()
		|| Event.Payload.IsType<FInputEventMouseDoubleClick>()
		|| Event.Payload.IsType<FInputEventMouseWheel>();
}

void FInputReplayPlayer::PreparePollWindow()
{
	check(IsInGameThread());
	if (bNeedsPollWindow)
	{
		const TSharedPtr<FGenericWindow> Window = ResolveTargetWindow();
		if (Window.IsValid())
		{
			PollWindows.AddUnique(Window);
		}
		PollDevice->SetTargetWindow(Window);
	}
}

#if WITH_DEV_AUTOMATION_TESTS
void FInputReplayPlayer::AttachTestDevice(const TSharedRef<FGenericApplicationMessageHandler>& Handler)
{
	check(IsInGameThread() && !PollDevice.IsValid());
	PollDevice = MakeShared<FInputReplayPollDevice>(Handler);
	PollDeviceApplication = FGenericPlatformInputPump::Get().GetApplication();
}

void FInputReplayPlayer::PollTestDevice(EInputEventChannel Channel, double ScriptTime)
{
	check(IsInGameThread() && PollDevice.IsValid());
	PollDevice->PollAt(Channel, ScriptTime);
}
#endif

bool FInputReplayPlayer::StartDevicePlayback(FString& OutError)
{
	check(IsInGameThread());
	TSharedPtr<GenericApplication> App = FGenericPlatformInputPump::Get().GetApplication();
	if (!App.IsValid())
	{
		OutError = TEXT("No platform application registered (headless process?).");
		return false;
	}

	if (!PollDevice.IsValid() || PollDeviceApplication.Pin() != App)
	{
		PollDevice = MakeShared<FInputReplayPollDevice>(App->GetMessageHandler());
		PollDeviceApplication = App;
		App->AddExternalInputDevice(PollDevice);
	}

	bNeedsPollWindow = false;
	PollWindows.Reset();
	TArray<FInputReplayEvent> PlatformEvents;
	TArray<FInputReplayEvent> GameEvents;
	for (const FInputReplayEvent& Event : Events)
	{
		if (!IsDevicePollEvent(Event))
		{
			continue;
		}

		TArray<FInputReplayEvent>& ChannelEvents = Event.Channel == EInputEventChannel::Platform ? PlatformEvents : GameEvents;
		FInputReplayEvent& DeviceEvent = ChannelEvents.Add_GetRef(Event);
		bNeedsPollWindow |= Event.bHadWindow && Event.Channel == EInputEventChannel::Platform;
		if (FInputEventControllerAnalog* Analog = DeviceEvent.Payload.TryGet<FInputEventControllerAnalog>())
		{
			ResolveUserAndDevice(Analog->PlatformUser, Analog->InputDevice);
		}
		else if (FInputEventControllerButton* Button = DeviceEvent.Payload.TryGet<FInputEventControllerButton>())
		{
			ResolveUserAndDevice(Button->PlatformUser, Button->InputDevice);
		}
		else if (FInputEventMotion* Motion = DeviceEvent.Payload.TryGet<FInputEventMotion>())
		{
			ResolveUserAndDevice(Motion->PlatformUser, Motion->InputDevice);
		}
	}

	PreparePollWindow();
	PollDevice->Start(MoveTemp(PlatformEvents), MoveTemp(GameEvents), StartCycles, Options.TimeScale, FilePath);
	return true;
}

bool FInputReplayPlayer::LoadAndPlay(const FString& InFilePath, const FPlaybackOptions& InOptions, FString& OutError)
{
	return LoadFile(InFilePath, InOptions, OutError) && StartLoaded(OutError);
}

void FInputReplayPlayer::Stop()
{
	check(IsInGameThread());

	if (!bPlaying)
	{
		return;
	}

	// Defer changes to the game-thread loop. Stop the device before it can send another event.
	if (bDispatching)
	{
		if (!bStopRequested && Options.DevicePollMode != 0 && PollDevice.IsValid())
		{
			bStopRequested = true;
			FInputThread::FScopedSuspend InputThreadSuspend;
			PollDevice->Stop();
		}
		bStopRequested = true;
		return;
	}

	auto StopPlaybackAndReleaseInputs = [this]()
	{
		TGuardValue<bool> DispatchGuard(bDispatching, true);
		if (PollDevice.IsValid())
		{
			PollDevice->Stop();
		}
		PollWindows.Reset();
		bNeedsPollWindow = false;
		ReleaseHeldInputs();
		bPlaying = false;
		bStopRequested = false;
	};

	if (Options.DevicePollMode != 0 && PollDevice.IsValid())
	{
		// Join any active device poll before playback state or held input changes.
		FInputThread::FScopedSuspend InputThreadSuspend;
		StopPlaybackAndReleaseInputs();
	}
	else
	{
		StopPlaybackAndReleaseInputs();
	}

	UE_LOGF(LogInputReplay, Log, "Stopped playback of '%ls' (%d/%d events dispatched).", *FilePath, DispatchedCount, Events.Num());
}

double FInputReplayPlayer::GetElapsedSeconds() const
{
	if (!bPlaying)
	{
		return 0.0;
	}
	return FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - StartCycles) * Options.TimeScale;
}

void FInputReplayPlayer::Tick()
{
	check(IsInGameThread());

	if (bStopRequested)
	{
		bStopRequested = false;
		Stop();
	}

	if (!bPlaying)
	{
		return;
	}

	PreparePollWindow();
	const double Elapsed = GetElapsedSeconds();
	{
		TGuardValue<bool> DispatchGuard(bDispatching, true);
		while (!bStopRequested && NextEventIndex < Events.Num() && Events[NextEventIndex].TimeSeconds <= Elapsed)
		{
			// Dispatch a copy: a replayed event can synchronously re-enter this
			// player (recorded console commands), and while LoadAndPlay refuses
			// re-entry and Stop defers, a reference into Events must never be
			// held across arbitrary Slate processing.
			const FInputReplayEvent EventCopy = Events[NextEventIndex];
			++NextEventIndex;
			++DispatchedCount;

			// Counted so progress still reaches the event count, but not reported
			// as played: DispatchEvent does not replay these, and PollDevice plays
			// its own off the game thread.
			if (EventCopy.Payload.IsType<FInputEventDeviceMappingChange>() || EventCopy.Payload.IsType<FInputEventFlush>() || IsDevicePollEvent(EventCopy))
			{
				continue;
			}

			DispatchEvent(EventCopy);

			if (UE_LOG_ACTIVE(LogInputReplay, Verbose))
			{
				UE_LOGF(LogInputReplay, Verbose, "Played %ls", *UE::InputReplay::EventToJsonLine(EventCopy));
			}
			OnEventDispatched.ExecuteIfBound(EventCopy);
		}

		// Kept inside the dispatch guard: ReleaseHeldInputs below synthesizes
		// releases that can re-enter Stop() (a recorded input bound to
		// Input.Replay.Stop). The guard makes that Stop() defer via bStopRequested
		// instead of running the full stop path under us and then rewinding
		// NextEventIndex/StartCycles on an already-stopped player.
		const bool bDevicePlaybackFinished = Options.DevicePollMode == 0 || !PollDevice.IsValid() || PollDevice->IsFinished();
		if (!bStopRequested && NextEventIndex >= Events.Num() && bDevicePlaybackFinished)
		{
			if (Options.bLoop)
			{
				// Release held input before the next pass. Stop can re-enter from a release callback.
				ReleaseHeldInputs();
				if (bStopRequested)
				{
					return;
				}

				NextEventIndex = 0;
				StartCycles = FPlatformTime::Cycles64();

				// Restart both poll channels from the same clock for the next game-thread tick.
				FString Error;
				if (Options.DevicePollMode != 0 && !StartDevicePlayback(Error))
				{
					UE_LOGF(LogInputReplay, Warning, "Stopped looping playback of '%ls': could not restart device-poll playback (%ls).", *FilePath, *Error);
					bPlaying = false;
				}
				return;
			}
			else
			{
				UE_LOGF(LogInputReplay, Log, "Playback of '%ls' finished (%d events).", *FilePath, DispatchedCount);
				ReleaseHeldInputs();
				PollWindows.Reset();
				bNeedsPollWindow = false;
				bPlaying = false;
			}
		}
	}
}

void FInputReplayPlayer::ResolveUserAndDevice(FPlatformUserId& InOutUser, FInputDeviceId& InOutDevice) const
{
	if (Options.bRemapToPrimaryUser)
	{
		IPlatformInputDeviceMapper& Mapper = IPlatformInputDeviceMapper::Get();
		InOutUser = Mapper.GetPrimaryPlatformUser();
		InOutDevice = Mapper.GetDefaultInputDevice();
	}
}

TSharedPtr<FGenericWindow> FInputReplayPlayer::ResolveTargetWindow() const
{
	check(IsInGameThread());
#if WITH_DEV_AUTOMATION_TESTS
	if (UE::InputReplay::Private::GTargetWindowTestResolver)
	{
		return UE::InputReplay::Private::GTargetWindowTestResolver();
	}
#endif
	if (FSlateApplication::IsInitialized())
	{
		TSharedPtr<SWindow> ActiveWindow = FSlateApplication::Get().GetActiveTopLevelWindow();
		if (ActiveWindow.IsValid())
		{
			return ActiveWindow->GetNativeWindow();
		}
	}
	return nullptr;
}

void FInputReplayPlayer::MoveCursorTo(const FVector2D& Position) const
{
	TSharedPtr<GenericApplication> App = FGenericPlatformInputPump::Get().GetApplication();
	if (App.IsValid() && App->Cursor.IsValid())
	{
		App->Cursor->SetPosition(FMath::RoundToInt32(Position.X), FMath::RoundToInt32(Position.Y));
	}
}

void FInputReplayPlayer::DispatchEvent(const FInputReplayEvent& Event)
{
	TSharedPtr<GenericApplication> App = FGenericPlatformInputPump::Get().GetApplication();
	if (!App.IsValid())
	{
		return;
	}

	const TSharedRef<FGenericApplicationMessageHandler> Handler = App->GetMessageHandler();

	// Injection scope: lets a consume-real-input recording wrapper distinguish
	// these calls from hardware. Channel scope: if the handler is the
	// input-thread proxy, the event is enqueued on its recorded lane.
	FInputReplayInjectionScope InjectionScope;
	FGenericPlatformInputPump::FScopedInputChannel ChannelScope(Event.Channel);

	if (const FInputEventKeyChar* KeyChar = Event.Payload.TryGet<FInputEventKeyChar>())
	{
		Handler->OnKeyChar(KeyChar->Character, KeyChar->bRepeat);
	}
	else if (const FInputEventKeyDown* KeyDown = Event.Payload.TryGet<FInputEventKeyDown>())
	{
		HeldKeys.Add(KeyDown->KeyCode, KeyDown->CharacterCode);
		Handler->OnKeyDown(KeyDown->KeyCode, KeyDown->CharacterCode, KeyDown->bRepeat);
	}
	else if (const FInputEventKeyUp* KeyUp = Event.Payload.TryGet<FInputEventKeyUp>())
	{
		HeldKeys.Remove(KeyUp->KeyCode);
		Handler->OnKeyUp(KeyUp->KeyCode, KeyUp->CharacterCode, KeyUp->bRepeat);
	}
	else if (const FInputEventMouseDown* MouseDown = Event.Payload.TryGet<FInputEventMouseDown>())
	{
		HeldMouseButtons.Add(static_cast<int32>(MouseDown->Button));
		const TSharedPtr<FGenericWindow> Window = Event.bHadWindow ? ResolveTargetWindow() : nullptr;
		if (MouseDown->CursorPos.IsSet())
		{
			MoveCursorTo(MouseDown->CursorPos.GetValue());
			Handler->OnMouseDown(Window, MouseDown->Button, MouseDown->CursorPos.GetValue());
		}
		else
		{
			if (Event.CursorSnapshot.IsSet())
			{
				MoveCursorTo(Event.CursorSnapshot.GetValue());
			}
			Handler->OnMouseDown(Window, MouseDown->Button);
		}
	}
	else if (const FInputEventMouseUp* MouseUp = Event.Payload.TryGet<FInputEventMouseUp>())
	{
		HeldMouseButtons.Remove(static_cast<int32>(MouseUp->Button));
		if (MouseUp->CursorPos.IsSet())
		{
			MoveCursorTo(MouseUp->CursorPos.GetValue());
			Handler->OnMouseUp(MouseUp->Button, MouseUp->CursorPos.GetValue());
		}
		else
		{
			if (Event.CursorSnapshot.IsSet())
			{
				MoveCursorTo(Event.CursorSnapshot.GetValue());
			}
			Handler->OnMouseUp(MouseUp->Button);
		}
	}
	else if (const FInputEventMouseDoubleClick* DoubleClick = Event.Payload.TryGet<FInputEventMouseDoubleClick>())
	{
		// A double-click presses the button; its matching release arrives as a
		// separate MouseUp. Track it as held (like MouseDown) so a stop between
		// the two still synthesizes the release in ReleaseHeldInputs instead of
		// leaving Slate with the button logically down.
		HeldMouseButtons.Add(static_cast<int32>(DoubleClick->Button));
		const TSharedPtr<FGenericWindow> Window = Event.bHadWindow ? ResolveTargetWindow() : nullptr;
		if (DoubleClick->CursorPos.IsSet())
		{
			MoveCursorTo(DoubleClick->CursorPos.GetValue());
			Handler->OnMouseDoubleClick(Window, DoubleClick->Button, DoubleClick->CursorPos.GetValue());
		}
		else
		{
			if (Event.CursorSnapshot.IsSet())
			{
				MoveCursorTo(Event.CursorSnapshot.GetValue());
			}
			Handler->OnMouseDoubleClick(Window, DoubleClick->Button);
		}
	}
	else if (const FInputEventMouseWheel* Wheel = Event.Payload.TryGet<FInputEventMouseWheel>())
	{
		if (Wheel->CursorPos.IsSet())
		{
			MoveCursorTo(Wheel->CursorPos.GetValue());
			Handler->OnMouseWheel(Wheel->Delta, Wheel->CursorPos.GetValue());
		}
		else
		{
			if (Event.CursorSnapshot.IsSet())
			{
				MoveCursorTo(Event.CursorSnapshot.GetValue());
			}
			Handler->OnMouseWheel(Wheel->Delta);
		}
	}
	else if (Event.Payload.IsType<FInputEventMouseMove>())
	{
		// Slate resolves OnMouseMove against the live OS cursor, so restore the
		// recorded position first; without a snapshot the move is meaningless.
		if (Event.CursorSnapshot.IsSet())
		{
			MoveCursorTo(Event.CursorSnapshot.GetValue());
			Handler->OnMouseMove();
		}
	}
	else if (const FInputEventRawMouseMove* RawMove = Event.Payload.TryGet<FInputEventRawMouseMove>())
	{
		Handler->OnRawMouseMove(RawMove->X, RawMove->Y);
	}
	else if (Event.Payload.IsType<FInputEventCursorSet>())
	{
		if (Event.CursorSnapshot.IsSet())
		{
			MoveCursorTo(Event.CursorSnapshot.GetValue());
		}
		Handler->OnCursorSet();
	}
	else if (const FInputEventControllerAnalog* Analog = Event.Payload.TryGet<FInputEventControllerAnalog>())
	{
		FPlatformUserId User = Analog->PlatformUser;
		FInputDeviceId Device = Analog->InputDevice;
		ResolveUserAndDevice(User, Device);
		Handler->OnControllerAnalog(Analog->KeyName, User, Device, Analog->AnalogValue);
	}
	else if (const FInputEventControllerButton* Button = Event.Payload.TryGet<FInputEventControllerButton>())
	{
		FPlatformUserId User = Button->PlatformUser;
		FInputDeviceId Device = Button->InputDevice;
		ResolveUserAndDevice(User, Device);
		if (Button->bPressed)
		{
			HeldControllerButtons.Add(MakeTuple(Button->KeyName, User.GetInternalId(), Device.GetId()));
			Handler->OnControllerButtonPressed(Button->KeyName, User, Device, Button->bRepeat);
		}
		else
		{
			HeldControllerButtons.Remove(MakeTuple(Button->KeyName, User.GetInternalId(), Device.GetId()));
			Handler->OnControllerButtonReleased(Button->KeyName, User, Device, Button->bRepeat);
		}
	}
	else if (Event.Payload.IsType<FInputEventBeginGesture>())
	{
		Handler->OnBeginGesture();
	}
	else if (Event.Payload.IsType<FInputEventEndGesture>())
	{
		Handler->OnEndGesture();
	}
	else if (const FInputEventTouchGesture* TouchGesture = Event.Payload.TryGet<FInputEventTouchGesture>())
	{
		Handler->OnTouchGesture(TouchGesture->GestureType, TouchGesture->Delta, TouchGesture->WheelDelta, TouchGesture->bIsDirectionInvertedFromDevice);
	}
	else if (const FInputEventNativeGesture* NativeGesture = Event.Payload.TryGet<FInputEventNativeGesture>())
	{
		FPlatformUserId User = NativeGesture->PlatformUser;
		FInputDeviceId Device = NativeGesture->InputDevice;
		ResolveUserAndDevice(User, Device);
		switch (NativeGesture->Phase)
		{
		case ENativeGesturePhase::Begin:
			Handler->OnNativeGestureBegin(NativeGesture->GestureType, NativeGesture->Delta, NativeGesture->Value, NativeGesture->bIsDirectionInvertedFromDevice, User, Device);
			break;
		case ENativeGesturePhase::Update:
			Handler->OnNativeGestureUpdate(NativeGesture->GestureType, NativeGesture->Delta, NativeGesture->Value, NativeGesture->bIsDirectionInvertedFromDevice, User, Device);
			break;
		case ENativeGesturePhase::End:
			Handler->OnNativeGestureEnd(NativeGesture->GestureType, NativeGesture->Delta, NativeGesture->Value, NativeGesture->bIsDirectionInvertedFromDevice, User, Device);
			break;
		}
	}
	else if (const FInputEventTouch* Touch = Event.Payload.TryGet<FInputEventTouch>())
	{
		FPlatformUserId User = Touch->PlatformUser;
		FInputDeviceId Device = Touch->InputDevice;
		ResolveUserAndDevice(User, Device);
		switch (Touch->Phase)
		{
		case ETouchEventPhase::Started:
		{
			HeldTouches.Add(Touch->TouchIndex, MakeTuple(Touch->Location, User.GetInternalId(), Device.GetId()));
			const TSharedPtr<FGenericWindow> Window = Event.bHadWindow ? ResolveTargetWindow() : nullptr;
			Handler->OnTouchStarted(Window, Touch->Location, Touch->Force, Touch->TouchIndex, User, Device);
			break;
		}
		case ETouchEventPhase::Moved:
			HeldTouches.Add(Touch->TouchIndex, MakeTuple(Touch->Location, User.GetInternalId(), Device.GetId()));
			Handler->OnTouchMoved(Touch->Location, Touch->Force, Touch->TouchIndex, User, Device);
			break;
		case ETouchEventPhase::Ended:
			HeldTouches.Remove(Touch->TouchIndex);
			Handler->OnTouchEnded(Touch->Location, Touch->TouchIndex, User, Device);
			break;
		case ETouchEventPhase::ForceChanged:
			Handler->OnTouchForceChanged(Touch->Location, Touch->Force, Touch->TouchIndex, User, Device);
			break;
		case ETouchEventPhase::FirstMove:
			HeldTouches.Add(Touch->TouchIndex, MakeTuple(Touch->Location, User.GetInternalId(), Device.GetId()));
			Handler->OnTouchFirstMove(Touch->Location, Touch->Force, Touch->TouchIndex, User, Device);
			break;
		}
	}
	else if (const FInputEventMotion* Motion = Event.Payload.TryGet<FInputEventMotion>())
	{
		FPlatformUserId User = Motion->PlatformUser;
		FInputDeviceId Device = Motion->InputDevice;
		ResolveUserAndDevice(User, Device);
		Handler->OnMotionDetected(Motion->Tilt, Motion->RotationRate, Motion->Gravity, Motion->Acceleration, User, Device);
	}
	// FInputEventDeviceMappingChange and FInputEventFlush are recorded so a
	// recording shows device reconnects and pipeline flushes, but they are not
	// replayed: re-mapping devices or flushing consumers would act on the live
	// session's device state, not the recorded one.
}

void FInputReplayPlayer::ReleaseHeldInputs()
{
	TSharedPtr<GenericApplication> App = FGenericPlatformInputPump::Get().GetApplication();
	if (!App.IsValid())
	{
		HeldKeys.Empty();
		HeldMouseButtons.Empty();
		HeldControllerButtons.Empty();
		HeldTouches.Empty();
		return;
	}

	const TSharedRef<FGenericApplicationMessageHandler> Handler = App->GetMessageHandler();
	FInputReplayInjectionScope InjectionScope;

	// Move each container out before iterating: a synthesized release entering
	// Slate can re-enter Stop -> ReleaseHeldInputs, which must find empty
	// containers rather than the ones being walked.
	{
		FGenericPlatformInputPump::FScopedInputChannel ChannelScope(EInputEventChannel::Platform);

		const TMap<int32, uint32> KeysToRelease = MoveTemp(HeldKeys);
		HeldKeys.Reset();
		for (const TPair<int32, uint32>& Key : KeysToRelease)
		{
			Handler->OnKeyUp(Key.Key, Key.Value, /*IsRepeat*/ false);
		}

		const TSet<int32> MouseButtonsToRelease = MoveTemp(HeldMouseButtons);
		HeldMouseButtons.Reset();
		for (int32 Button : MouseButtonsToRelease)
		{
			Handler->OnMouseUp(static_cast<EMouseButtons::Type>(Button));
		}

		const TMap<int32, TTuple<FVector2D, int32, int32>> TouchesToRelease = MoveTemp(HeldTouches);
		HeldTouches.Reset();
		for (const TPair<int32, TTuple<FVector2D, int32, int32>>& Touch : TouchesToRelease)
		{
			Handler->OnTouchEnded(Touch.Value.Get<0>(), Touch.Key, FPlatformUserId::CreateFromInternalId(Touch.Value.Get<1>()), FInputDeviceId::CreateFromInternalId(Touch.Value.Get<2>()));
		}
	}

	{
		FGenericPlatformInputPump::FScopedInputChannel ChannelScope(EInputEventChannel::Game);

		const TSet<TTuple<FName, int32, int32>> ControllerButtonsToRelease = MoveTemp(HeldControllerButtons);
		HeldControllerButtons.Reset();
		for (const TTuple<FName, int32, int32>& Button : ControllerButtonsToRelease)
		{
			Handler->OnControllerButtonReleased(Button.Get<0>(), FPlatformUserId::CreateFromInternalId(Button.Get<1>()), FInputDeviceId::CreateFromInternalId(Button.Get<2>()), /*IsRepeat*/ false);
		}
	}
}
