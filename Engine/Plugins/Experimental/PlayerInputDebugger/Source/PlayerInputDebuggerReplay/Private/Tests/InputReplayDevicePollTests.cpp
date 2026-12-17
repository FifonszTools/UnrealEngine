// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/Async.h"
#include "Containers/StringConv.h"
#include "CoreGlobals.h"
#include "Framework/Application/SlateApplication.h"
#include "GenericPlatform/GenericApplication.h"
#include "GenericPlatform/GenericPlatformInputPump.h"
#include "GenericPlatform/ICursor.h"
#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/InputThread.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTLS.h"
#include "HAL/PlatformTime.h"
#include "InputReplayLog.h"
#include "InputReplayPlayer.h"
#include "InputReplaySerialization.h"
#include "InputReplayService.h"
#include "Misc/App.h"
#include "Misc/CommandLine.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/ScopeLock.h"
#include "Templates/Function.h"
#include "Widgets/SWindow.h"

namespace UE::InputReplay::Private
{
	using FDevicePollTestObserver = TFunction<void(EInputEventChannel, FName, uint32, uint64)>;
	using FDevicePollTestEventObserver = TFunction<void(const FInputReplayEvent&, uint64, uint64)>;
	using FDevicePollTestAnalogObserver = TFunction<void(FName, float, double, const FString&, bool, bool, uint32, uint64, uint64)>;
	using FDevicePollTestBeforeDispatchObserver = TFunction<void(EInputEventChannel, FName, uint32)>;
	using FTargetWindowTestResolver = TFunction<TSharedPtr<FGenericWindow>()>;
	void SetDevicePollTestObserver(FDevicePollTestObserver Observer);
	void SetDevicePollTestEventObserver(FDevicePollTestEventObserver Observer);
	void SetDevicePollTestAnalogObserver(FDevicePollTestAnalogObserver Observer);
	void SetDevicePollTestBeforeDispatchObserver(FDevicePollTestBeforeDispatchObserver Observer);
	bool RunDevicePollSynchronousStopTest(TArray<bool>& OutEdges);
	void SetTargetWindowTestResolver(FTargetWindowTestResolver Resolver);
}

namespace UE::InputReplay::DevicePollTest
{
	class FScopedReplayCVars
	{
	public:
		FScopedReplayCVars()
			: Tag(*FGuid::NewGuid().ToString(EGuidFormats::Digits))
		{
		}

		~FScopedReplayCVars()
		{
			Restore();
		}

		bool Set(const TCHAR* Name, const FString& Value)
		{
			IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
			if (Variable == nullptr)
			{
				return false;
			}

			// Keep the existing priority if the console already set the required value.
			if (Variable->GetString() == Value)
			{
				return true;
			}

			if (!Saved.ContainsByPredicate([Variable](const FSavedValue& SavedValue)
			{
				return SavedValue.Variable == Variable;
			}))
			{
				FSavedValue& SavedValue = Saved.AddDefaulted_GetRef();
				SavedValue.Variable = Variable;
				SavedValue.Value = Variable->GetString();
				SavedValue.Priority = static_cast<EConsoleVariableFlags>(Variable->GetFlags() & ECVF_SetByMask);
			}

			Variable->Set(*Value, ECVF_SetByTemp, Tag);
			return static_cast<EConsoleVariableFlags>(Variable->GetFlags() & ECVF_SetByMask) == ECVF_SetByTemp;
		}

		bool SetPlayback(int32 Mode, bool bLoop = false)
		{
			if (!Set(TEXT("Input.Replay.Loop"), bLoop ? TEXT("1") : TEXT("0"))
				|| !Set(TEXT("Input.Replay.TimeScale"), TEXT("1"))
				|| !Set(TEXT("Input.Replay.InjectAtDevicePoll"), FString::FromInt(Mode)))
			{
				return false;
			}

			IConsoleVariable* LoopCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Input.Replay.Loop"));
			IConsoleVariable* TimeScaleCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Input.Replay.TimeScale"));
			IConsoleVariable* ModeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Input.Replay.InjectAtDevicePoll"));
			return LoopCVar != nullptr && TimeScaleCVar != nullptr && ModeCVar != nullptr
				&& LoopCVar->GetBool() == bLoop && FMath::IsNearlyEqual(TimeScaleCVar->GetFloat(), 1.0f) && ModeCVar->GetInt() == Mode;
		}

		void Restore()
		{
			if (bRestored)
			{
				return;
			}
			bRestored = true;
			for (int32 Index = Saved.Num() - 1; Index >= 0; --Index)
			{
				FSavedValue& SavedValue = Saved[Index];
				SavedValue.Variable->Unset(ECVF_SetByTemp, Tag);
			}
		}

		bool HasRestoredValuesAndPriority() const
		{
			for (const FSavedValue& SavedValue : Saved)
			{
				if (SavedValue.Variable->GetString() != SavedValue.Value
					|| static_cast<EConsoleVariableFlags>(SavedValue.Variable->GetFlags() & ECVF_SetByMask) != SavedValue.Priority)
				{
					return false;
				}
			}
			return true;
		}

	private:
		struct FSavedValue
		{
			IConsoleVariable* Variable = nullptr;
			FString Value;
			EConsoleVariableFlags Priority = ECVF_SetByConstructor;
		};

		TArray<FSavedValue> Saved;
		FName Tag;
		bool bRestored = false;
	};

	struct FCallbackEvidence
	{
		FName Kind;
		FName Key;
		float Value = 0.0f;
		double ScriptTimeSeconds = 0.0;
		FString ScriptIdentity;
		bool bHeldRepeat = false;
		bool bFinalNeutral = false;
		uint64 PollCycles = 0;
		uint64 HandlerReturnCycles = 0;
	};

	struct FAnalogCallbackEvidence
	{
		FName Key;
		float Value = 0.0f;
		double ScriptTimeSeconds = 0.0;
		FString ScriptIdentity;
		bool bHeldRepeat = false;
		bool bFinalNeutral = false;
		uint32 ThreadId = 0;
		uint64 PollCycles = 0;
		uint64 HandlerReturnCycles = 0;
	};

	struct FPollReceiptState
	{
		mutable FCriticalSection Lock;
		TArray<TTuple<EInputEventChannel, FName, uint32, uint64>> Samples;
		TArray<FAnalogCallbackEvidence> AnalogCallbacks;
		TArray<FCallbackEvidence> CallbackEvidence;

		void Add(EInputEventChannel Channel, FName Payload, uint32 ThreadId, uint64 ReceiptCycles)
		{
			FScopeLock ScopeLock(&Lock);
			Samples.Emplace(Channel, Payload, ThreadId, ReceiptCycles);
		}

		void AddEvent(const FInputReplayEvent& Event, uint64 PollCycles, uint64 HandlerReturnCycles)
		{
			const FInputEventControllerButton* Button = Event.Payload.TryGet<FInputEventControllerButton>();
			if (Button == nullptr)
			{
				return;
			}
			FScopeLock ScopeLock(&Lock);
			FCallbackEvidence& Evidence = CallbackEvidence.AddDefaulted_GetRef();
			Evidence.Kind = Button->bPressed ? FName(TEXT("ButtonDown")) : FName(TEXT("ButtonUp"));
			Evidence.Key = Button->KeyName;
			Evidence.ScriptTimeSeconds = Event.TimeSeconds;
			Evidence.PollCycles = PollCycles;
			Evidence.HandlerReturnCycles = HandlerReturnCycles;
		}

		void AddAnalog(FName Key, float Value, double ScriptTimeSeconds, const FString& ScriptIdentity,
			bool bHeldRepeat, bool bFinalNeutral, uint32 ThreadId, uint64 PollCycles, uint64 HandlerReturnCycles)
		{
			FScopeLock ScopeLock(&Lock);
			FAnalogCallbackEvidence& Analog = AnalogCallbacks.AddDefaulted_GetRef();
			Analog.Key = Key;
			Analog.Value = Value;
			Analog.ScriptTimeSeconds = ScriptTimeSeconds;
			Analog.ScriptIdentity = ScriptIdentity;
			Analog.bHeldRepeat = bHeldRepeat;
			Analog.bFinalNeutral = bFinalNeutral;
			Analog.ThreadId = ThreadId;
			Analog.PollCycles = PollCycles;
			Analog.HandlerReturnCycles = HandlerReturnCycles;
			FCallbackEvidence& Evidence = CallbackEvidence.AddDefaulted_GetRef();
			Evidence.Kind = bFinalNeutral ? FName(TEXT("AnalogNeutral")) : bHeldRepeat ? FName(TEXT("AnalogHeld")) : FName(TEXT("AnalogSample"));
			Evidence.Key = Key;
			Evidence.Value = Value;
			Evidence.ScriptTimeSeconds = ScriptTimeSeconds;
			Evidence.ScriptIdentity = ScriptIdentity;
			Evidence.bHeldRepeat = bHeldRepeat;
			Evidence.bFinalNeutral = bFinalNeutral;
			Evidence.PollCycles = PollCycles;
			Evidence.HandlerReturnCycles = HandlerReturnCycles;
		}

		TArray<TTuple<EInputEventChannel, FName, uint32, uint64>> Copy() const
		{
			FScopeLock ScopeLock(&Lock);
			return Samples;
		}

		TArray<FAnalogCallbackEvidence> CopyAnalogCallbacks() const
		{
			FScopeLock ScopeLock(&Lock);
			return AnalogCallbacks;
		}

		TArray<FCallbackEvidence> CopyCallbackEvidence() const
		{
			FScopeLock ScopeLock(&Lock);
			return CallbackEvidence;
		}

		bool HasSample(FName Payload) const
		{
			FScopeLock ScopeLock(&Lock);
			return Samples.ContainsByPredicate([Payload](const TTuple<EInputEventChannel, FName, uint32, uint64>& Sample)
			{
				return Sample.Get<1>() == Payload;
			});
		}

		void SetStopSucceeded(bool bInStopSucceeded)
		{
			FScopeLock ScopeLock(&Lock);
			bStopSucceeded = bInStopSucceeded;
		}

		bool TryScheduleStop()
		{
			FScopeLock ScopeLock(&Lock);
			if (bStopScheduled)
			{
				return false;
			}
			bStopScheduled = true;
			return true;
		}

		bool DidStop() const
		{
			FScopeLock ScopeLock(&Lock);
			return bStopSucceeded;
		}

		void MarkHandlerReturned()
		{
			FScopeLock ScopeLock(&Lock);
			bHandlerReturnedAfterStop |= bStopSucceeded;
		}

		bool DidHandlerReturnAfterStop() const
		{
			FScopeLock ScopeLock(&Lock);
			return bHandlerReturnedAfterStop;
		}

	private:
		bool bStopSucceeded = false;
		bool bStopScheduled = false;
		bool bHandlerReturnedAfterStop = false;
	};

	class FScopedPollReceipt
	{
	public:
		explicit FScopedPollReceipt(FInputReplayService* InStopService = nullptr)
			: State(MakeShared<FPollReceiptState>())
		{
			const TSharedRef<FPollReceiptState> Receipt = State.ToSharedRef();
			UE::InputReplay::Private::SetDevicePollTestObserver(
				[Receipt](EInputEventChannel Channel, FName Payload, uint32 ThreadId, uint64 ReceiptCycles)
				{
					Receipt->Add(Channel, Payload, ThreadId, ReceiptCycles);
					Receipt->MarkHandlerReturned();
				});
			UE::InputReplay::Private::SetDevicePollTestEventObserver(
				[Receipt](const FInputReplayEvent& Event, uint64 PollCycles, uint64 HandlerReturnCycles)
				{
					Receipt->AddEvent(Event, PollCycles, HandlerReturnCycles);
				});
			UE::InputReplay::Private::SetDevicePollTestAnalogObserver(
				[Receipt](FName Key, float Value, double ScriptTimeSeconds, const FString& ScriptIdentity,
					bool bHeldRepeat, bool bFinalNeutral, uint32 ThreadId, uint64 PollCycles, uint64 HandlerReturnCycles)
				{
					Receipt->AddAnalog(Key, Value, ScriptTimeSeconds, ScriptIdentity, bHeldRepeat, bFinalNeutral, ThreadId, PollCycles, HandlerReturnCycles);
				});
			if (InStopService != nullptr)
			{
				UE::InputReplay::Private::SetDevicePollTestBeforeDispatchObserver(
					[Receipt, InStopService](EInputEventChannel, FName, uint32)
					{
						if (!Receipt->TryScheduleStop())
						{
							return;
						}
						AsyncTask(ENamedThreads::GameThread, [Receipt, InStopService]()
						{
							FString Message;
							Receipt->SetStopSucceeded(InStopService->StopPlayback(Message));
						});
						if (!IsInGameThread())
						{
							FPlatformProcess::Sleep(0.05f);
						}
					});
			}
		}

		~FScopedPollReceipt()
		{
			UE::InputReplay::Private::SetDevicePollTestObserver(UE::InputReplay::Private::FDevicePollTestObserver());
			UE::InputReplay::Private::SetDevicePollTestEventObserver(UE::InputReplay::Private::FDevicePollTestEventObserver());
			UE::InputReplay::Private::SetDevicePollTestAnalogObserver(UE::InputReplay::Private::FDevicePollTestAnalogObserver());
			UE::InputReplay::Private::SetDevicePollTestBeforeDispatchObserver(UE::InputReplay::Private::FDevicePollTestBeforeDispatchObserver());
		}

		TArray<TTuple<EInputEventChannel, FName, uint32, uint64>> Copy() const
		{
			return State->Copy();
		}

		TArray<FAnalogCallbackEvidence> CopyAnalogCallbacks() const
		{
			return State->CopyAnalogCallbacks();
		}

		TArray<FCallbackEvidence> CopyCallbackEvidence() const
		{
			return State->CopyCallbackEvidence();
		}

		bool HasSample(FName Payload) const
		{
			return State->HasSample(Payload);
		}

		bool DidStopPlayback() const
		{
			return State->DidStop();
		}

		bool DidHandlerReturnAfterStop() const
		{
			return State->DidHandlerReturnAfterStop();
		}

	private:
		TSharedPtr<FPollReceiptState> State;
	};

	class FScopedTargetWindowSequence
	{
	public:
		FScopedTargetWindowSequence()
		{
			if (FSlateApplication::IsInitialized())
			{
				TSharedPtr<SWindow> ActiveWindow = FSlateApplication::Get().GetActiveTopLevelWindow();
				if (ActiveWindow.IsValid())
				{
					TargetWindow = ActiveWindow->GetNativeWindow();
				}
			}

			UE::InputReplay::Private::SetTargetWindowTestResolver([this]()
			{
				return ResolutionCount++ == 0 ? TargetWindow : TSharedPtr<FGenericWindow>();
			});
		}

		~FScopedTargetWindowSequence()
		{
			UE::InputReplay::Private::SetTargetWindowTestResolver(UE::InputReplay::Private::FTargetWindowTestResolver());
		}

		bool HasTargetWindow() const
		{
			return TargetWindow.IsValid();
		}

		int32 GetResolutionCount() const
		{
			return ResolutionCount;
		}

	private:
		TSharedPtr<FGenericWindow> TargetWindow;
		int32 ResolutionCount = 0;
	};

	class FScopedCursorRestore
	{
	public:
		FScopedCursorRestore()
			: Application(FGenericPlatformInputPump::Get().GetApplication())
		{
			if (Application.IsValid() && Application->Cursor.IsValid())
			{
				Position = Application->Cursor->GetPosition();
			}
		}

		~FScopedCursorRestore()
		{
			Restore();
		}

		bool SetTestPosition(const FVector2D& TestPosition)
		{
			if (!Application.IsValid() || !Application->Cursor.IsValid() || !Position.IsSet())
			{
				return false;
			}
			Application->Cursor->SetPosition(FMath::RoundToInt32(TestPosition.X), FMath::RoundToInt32(TestPosition.Y));
			return Application->Cursor->GetPosition().Equals(TestPosition);
		}

		bool IsAtPosition(const FVector2D& TestPosition) const
		{
			return Application.IsValid() && Application->Cursor.IsValid()
				&& Application->Cursor->GetPosition().Equals(TestPosition);
		}

		bool Restore()
		{
			if (bRestored)
			{
				return bRestoreSucceeded;
			}
			bRestored = true;
			if (Position.IsSet() && Application.IsValid() && Application->Cursor.IsValid())
			{
				Application->Cursor->SetPosition(FMath::RoundToInt32(Position->X), FMath::RoundToInt32(Position->Y));
				bRestoreSucceeded = Application->Cursor->GetPosition().Equals(Position.GetValue());
			}
			return bRestoreSucceeded;
		}

	private:
		TSharedPtr<GenericApplication> Application;
		TOptional<FVector2D> Position;
		bool bRestored = false;
		bool bRestoreSucceeded = false;
	};

	// Use the character alone because the native key code can vary.
	static FInputReplayEvent MakeKey(double Time, bool bPressed)
	{
		FInputReplayEvent Event;
		Event.TimeSeconds = Time;
		Event.Channel = EInputEventChannel::Platform;
		if (bPressed)
		{
			FInputEventKeyDown Key;
			Key.KeyCode = INDEX_NONE;
			Key.CharacterCode = TEXT('A');
			Event.Payload.Set<FInputEventKeyDown>(Key);
		}
		else
		{
			FInputEventKeyUp Key;
			Key.KeyCode = INDEX_NONE;
			Key.CharacterCode = TEXT('A');
			Event.Payload.Set<FInputEventKeyUp>(Key);
		}
		return Event;
	}

	static FInputReplayEvent MakeRawMove(double Time, int32 X, int32 Y)
	{
		FInputReplayEvent Event;
		Event.TimeSeconds = Time;
		Event.Channel = EInputEventChannel::Platform;
		Event.Payload.Set<FInputEventRawMouseMove>(FInputEventRawMouseMove{ X, Y });
		return Event;
	}

	static FInputReplayEvent MakeMouseButton(double Time, bool bPressed)
	{
		FInputReplayEvent Event;
		Event.TimeSeconds = Time;
		Event.Channel = EInputEventChannel::Platform;
		if (bPressed)
		{
			FInputEventMouseDown Mouse;
			Mouse.Button = EMouseButtons::Left;
			Event.Payload.Set<FInputEventMouseDown>(Mouse);
		}
		else
		{
			FInputEventMouseUp Mouse;
			Mouse.Button = EMouseButtons::Left;
			Event.Payload.Set<FInputEventMouseUp>(Mouse);
		}
		return Event;
	}

	static FInputReplayEvent MakeButton(double Time, bool bPressed)
	{
		FInputReplayEvent Event;
		Event.TimeSeconds = Time;
		Event.Channel = EInputEventChannel::Game;
		FInputEventControllerButton Button;
		Button.KeyName = FGamepadKeyNames::FaceButtonBottom;
		Button.bPressed = bPressed;
		Event.Payload.Set<FInputEventControllerButton>(Button);
		return Event;
	}

	static FInputReplayEvent MakeAnalog(double Time, float Value)
	{
		FInputReplayEvent Event;
		Event.TimeSeconds = Time;
		Event.Channel = EInputEventChannel::Game;
		FInputEventControllerAnalog Analog;
		Analog.KeyName = FGamepadKeyNames::LeftAnalogX;
		Analog.AnalogValue = Value;
		Event.Payload.Set<FInputEventControllerAnalog>(Analog);
		return Event;
	}

	static TArray<FInputReplayEvent> MakeMode0Events()
	{
		return { MakeKey(0.01, true), MakeRawMove(0.03, 4, -2), MakeKey(0.05, false) };
	}

	static TArray<FInputReplayEvent> MakeMode1Events()
	{
		return { MakeAnalog(0.01, 0.25f), MakeKey(0.01, true), MakeRawMove(0.02, 9, -4),
			MakeAnalog(0.03, 0.4f), MakeAnalog(0.03, 0.5f), MakeButton(0.03, true), MakeKey(0.04, false), MakeButton(0.06, false),
			MakeAnalog(0.10, 0.75f), MakeAnalog(0.19, 0.0f), MakeButton(0.28, true) };
	}

	static TArray<FInputReplayEvent> MakeMode2Events()
	{
		TArray<FInputReplayEvent> Events = MakeMode0Events();
		Events.Add(MakeMouseButton(0.07, true));
		Events.Add(MakeMouseButton(0.09, false));
		FInputReplayEvent DoubleClick;
		DoubleClick.TimeSeconds = 0.11;
		DoubleClick.Channel = EInputEventChannel::Platform;
		FInputEventMouseDoubleClick DoubleClickData;
		DoubleClickData.Button = EMouseButtons::Left;
		DoubleClick.Payload.Set<FInputEventMouseDoubleClick>(DoubleClickData);
		Events.Add(MoveTemp(DoubleClick));
		Events.Add(MakeMouseButton(0.13, false));
		FInputReplayEvent Wheel;
		Wheel.TimeSeconds = 0.15;
		Wheel.Channel = EInputEventChannel::Platform;
		FInputEventMouseWheel WheelData;
		WheelData.Delta = 1.0f;
		Wheel.Payload.Set<FInputEventMouseWheel>(WheelData);
		Events.Add(MoveTemp(Wheel));
		Events.Add(MakeMouseButton(0.28, true));
		Events.Add(MakeButton(0.04, true));
		Events.Add(MakeButton(0.06, false));
		Events.Add(MakeButton(0.28, true));
		return Events;
	}

	static TArray<FInputReplayEvent> MakeMode2FallbackEvents()
	{
		FInputReplayEvent Move = MakeRawMove(0.01, 11, -5);
		FInputReplayEvent Click = MakeMouseButton(0.03, true);
		Click.bHadWindow = true;
		FInputEventMouseDown* Mouse = Click.Payload.TryGet<FInputEventMouseDown>();
		Mouse->CursorPos = FVector2D(137.0, 83.0);
		FInputReplayEvent Release = MakeMouseButton(0.05, false);
		Release.CursorSnapshot = FVector2D(137.0, 83.0);
		FInputReplayEvent FocusLossClick = MakeMouseButton(0.07, true);
		FocusLossClick.bHadWindow = true;
		FInputEventMouseDown* FocusLossMouse = FocusLossClick.Payload.TryGet<FInputEventMouseDown>();
		FocusLossMouse->CursorPos = FVector2D(159.0, 97.0);
		FInputReplayEvent FocusLossRelease = MakeMouseButton(0.09, false);
		FocusLossRelease.CursorSnapshot = FVector2D(159.0, 97.0);
		return { Move, Click, Release, FocusLossClick, FocusLossRelease };
	}

	static FString MakeContent(const TArray<FInputReplayEvent>& Events)
	{
		FInputReplayFileHeader Header;
		Header.BuildVersion = TEXT("DevicePollTest");
		FString Content = HeaderToJsonLine(Header) + LINE_TERMINATOR;
		for (const FInputReplayEvent& Event : Events)
		{
			Content += EventToJsonLine(Event) + LINE_TERMINATOR;
		}
		return Content;
	}

	class FControlledPollHandler final : public FGenericApplicationMessageHandler
	{
	public:
		TArray<FName> Calls;
		TArray<float> Levels;
		TArray<FName> NeutralAxes;
		TArray<int32> RawValues;
		TArray<bool> HasWindow;
		TFunction<void()> OnRelease;
		TFunction<void()> OnLevel;
		bool bCorrectChannels = true;

		virtual bool OnControllerButtonPressed(FGamepadKeyNames::Type, FPlatformUserId, FInputDeviceId, bool) override
		{
			return Record(TEXT("Press"), EInputEventChannel::Game);
		}

		virtual bool OnControllerButtonReleased(FGamepadKeyNames::Type, FPlatformUserId, FInputDeviceId, bool) override
		{
			Record(TEXT("Release"), EInputEventChannel::Game);
			if (OnRelease)
			{
				OnRelease();
			}
			return false;
		}

		virtual bool OnControllerAnalog(FGamepadKeyNames::Type Key, FPlatformUserId, FInputDeviceId, float Level) override
		{
			Levels.Add(Level);
			if (FMath::IsNearlyZero(Level))
			{
				NeutralAxes.Add(Key);
				return Record(TEXT("Neutral"), EInputEventChannel::Game);
			}
			Record(TEXT("Level"), EInputEventChannel::Game);
			if (OnLevel)
			{
				OnLevel();
			}
			return false;
		}

		virtual bool OnRawMouseMove(int32 X, int32 Y) override
		{
			RawValues.Add(X);
			return Record(TEXT("Motion"), EInputEventChannel::Platform);
		}

		virtual bool OnMouseDown(const TSharedPtr<FGenericWindow>& Window, EMouseButtons::Type Button) override
		{
			HasWindow.Add(Window.IsValid());
			return Record(TEXT("Click"), EInputEventChannel::Platform);
		}

		virtual bool OnMouseUp(EMouseButtons::Type Button) override
		{
			return Record(TEXT("Up"), EInputEventChannel::Platform);
		}

	private:
		bool Record(FName Name, EInputEventChannel ExpectedChannel)
		{
			Calls.Add(Name);
			bCorrectChannels &= FGenericPlatformInputPump::GetCurrentChannel() == ExpectedChannel;
			return false;
		}
	};

	struct FControlledPlayback
	{
		TSharedRef<FControlledPollHandler> Handler = MakeShared<FControlledPollHandler>();
		FInputReplayPlayer Player;

		FControlledPlayback()
		{
			Player.AttachTestDevice(Handler);
		}

		~FControlledPlayback()
		{
			Handler->OnRelease = nullptr;
			Handler->OnLevel = nullptr;
			Player.Stop();
		}

		bool Start(const TArray<FInputReplayEvent>& Events, int32 Mode = 2, const TCHAR* Label = TEXT("Controlled"))
		{
			FInputReplayPlayer::FPlaybackOptions Options;
			Options.DevicePollMode = Mode;
			FString Error;
			return Player.LoadFromContent(MakeContent(Events), Label, Options, Error) && Player.StartLoaded(Error);
		}

		void Poll(double Time)
		{
			Player.PollTestDevice(EInputEventChannel::Platform, Time);
			Player.PollTestDevice(EInputEventChannel::Game, Time);
		}
	};

	static TArray<uint8> MakeBytes(const TArray<FInputReplayEvent>& Events)
	{
		const FTCHARToUTF8 Utf8(*MakeContent(Events));
		TArray<uint8> Bytes;
		Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
		return Bytes;
	}

	static bool LoadRecordedEvents(const FString& Path, TArray<FInputReplayEvent>& OutEvents)
	{
		TArray<FString> Lines;
		if (!FFileHelper::LoadFileToStringArray(Lines, *Path))
		{
			return false;
		}
		for (const FString& Line : Lines)
		{
			FInputReplayEvent Event;
			if (TryParseEventLine(Line, Event))
			{
				OutEvents.Add(MoveTemp(Event));
			}
		}
		return true;
	}

	static bool StartRecordingAndPlayback(FAutomationTestBase& Test, const TArray<FInputReplayEvent>& Events, FString& OutPath,
		FInputReplayService& Service)
	{
		const FString FileName = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(),
			FString::Printf(TEXT("InputReplayDevicePoll_%s.jsonl"), *FGuid::NewGuid().ToString(EGuidFormats::Digits))));
		FString Message;
		if (!Test.TestTrue(TEXT("The live recorder starts"), Service.StartRecording(FileName, Message)))
		{
			IFileManager::Get().Delete(*FileName);
			return false;
		}
		OutPath = FileName;
		if (!Test.TestTrue(TEXT("Playback starts through the application service"), Service.StartPlaybackFromMemory(MakeBytes(Events), Message)))
		{
			Service.StopRecording(Message);
			IFileManager::Get().Delete(*FileName);
			return false;
		}
		return true;
	}

	static void VerifyMode0(FAutomationTestBase& Test, const TArray<FInputReplayEvent>& Events)
	{
		Test.TestEqual(TEXT("Mode 0 preserves the exact echo count"), Events.Num(), 3);
		int32 KeyDown = 0;
		int32 KeyUp = 0;
		int32 RawMove = 0;
		for (const FInputReplayEvent& Event : Events)
		{
			KeyDown += Event.Payload.IsType<FInputEventKeyDown>() ? 1 : 0;
			KeyUp += Event.Payload.IsType<FInputEventKeyUp>() ? 1 : 0;
			if (const FInputEventRawMouseMove* Move = Event.Payload.TryGet<FInputEventRawMouseMove>())
			{
				RawMove += Move->X == 4 && Move->Y == -2 ? 1 : 0;
			}
		}
		Test.TestEqual(TEXT("Mode 0 keeps one key press"), KeyDown, 1);
		Test.TestEqual(TEXT("Mode 0 keeps one key release"), KeyUp, 1);
		Test.TestEqual(TEXT("Mode 0 keeps one exact raw-motion value"), RawMove, 1);
	}

	static void VerifyMode1(FAutomationTestBase& Test, const TArray<FInputReplayEvent>& Events,
		const TArray<TTuple<EInputEventChannel, FName, uint32, uint64>>& PollReceipts,
		const TArray<FAnalogCallbackEvidence>& AnalogCallbacks, const TArray<FCallbackEvidence>& CallbackEvidence)
	{
		TArray<FName> PlatformOrder;
		bool bOnlyExpectedEvents = true;
		TArray<float> AnalogLevels;
		TArray<bool> ButtonEdges;
		for (const FInputReplayEvent& Event : Events)
		{
			if (Event.Channel == EInputEventChannel::Platform)
			{
				bOnlyExpectedEvents &= Event.Payload.IsType<FInputEventKeyDown>() || Event.Payload.IsType<FInputEventKeyUp>()
					|| Event.Payload.IsType<FInputEventRawMouseMove>();
				if (Event.Payload.IsType<FInputEventKeyDown>())
				{
					PlatformOrder.Add(TEXT("KeyDown"));
				}
				else if (Event.Payload.IsType<FInputEventRawMouseMove>())
				{
					PlatformOrder.Add(TEXT("RawMouseMove"));
				}
				else if (Event.Payload.IsType<FInputEventKeyUp>())
				{
					PlatformOrder.Add(TEXT("KeyUp"));
				}
			}
			else if (const FInputEventControllerAnalog* Analog = Event.Payload.TryGet<FInputEventControllerAnalog>())
			{
				bOnlyExpectedEvents &= Analog->KeyName == FGamepadKeyNames::LeftAnalogX;
				AnalogLevels.Add(Analog->AnalogValue);
			}
			else if (const FInputEventControllerButton* Button = Event.Payload.TryGet<FInputEventControllerButton>())
			{
				bOnlyExpectedEvents &= Button->KeyName == FGamepadKeyNames::FaceButtonBottom;
				ButtonEdges.Add(Button->bPressed);
			}
			else
			{
				bOnlyExpectedEvents = false;
			}
		}
		Test.TestTrue(TEXT("Mode 1 rejects unexpected input contamination"), bOnlyExpectedEvents);
		Test.TestFalse(TEXT("The generic observer receives a duplicate analog event"), PollReceipts.ContainsByPredicate(
			[](const TTuple<EInputEventChannel, FName, uint32, uint64>& Receipt)
			{
				return Receipt.Get<0>() == EInputEventChannel::Game && Receipt.Get<1>() == FName(TEXT("ControllerAnalog"));
			}));
		Test.TestTrue(TEXT("Mode 1 preserves the raw mouse value"), Events.ContainsByPredicate([](const FInputReplayEvent& Event)
		{
			const FInputEventRawMouseMove* RawMove = Event.Payload.TryGet<FInputEventRawMouseMove>();
			return RawMove != nullptr && RawMove->X == 9 && RawMove->Y == -4;
		}));
		Test.TestTrue(TEXT("Mode 1 preserves the key value"), Events.ContainsByPredicate([](const FInputReplayEvent& Event)
		{
			const FInputEventKeyDown* Key = Event.Payload.TryGet<FInputEventKeyDown>();
			return Key != nullptr && Key->KeyCode == INDEX_NONE && Key->CharacterCode == TEXT('A');
		}));
		Test.TestEqual(TEXT("Mode 1 preserves Platform event count"), PlatformOrder.Num(), 3);
		if (PlatformOrder.Num() == 3)
		{
			Test.TestEqual(TEXT("Mode 1 preserves Platform order"), PlatformOrder[0], FName(TEXT("KeyDown")));
			Test.TestEqual(TEXT("Mode 1 preserves Platform motion between edges"), PlatformOrder[1], FName(TEXT("RawMouseMove")));
			Test.TestEqual(TEXT("Mode 1 preserves Platform release order"), PlatformOrder[2], FName(TEXT("KeyUp")));
		}
		Test.TestTrue(TEXT("Mode 1 records actual analog callbacks, including the final neutral level"), !AnalogLevels.IsEmpty()
			&& FMath::IsNearlyZero(AnalogLevels.Last()));
		Test.TestEqual(TEXT("Mode 1 keeps both button presses and their releases"), ButtonEdges.Num(), 4);
		if (ButtonEdges.Num() == 4)
		{
			Test.TestTrue(TEXT("Mode 1 keeps the button events in order on the Game channel"), ButtonEdges[0] && !ButtonEdges[1] && ButtonEdges[2] && !ButtonEdges[3]);
		}
		TArray<FAnalogCallbackEvidence> ScriptSamples;
		TMap<uint64, int32> NonCleanupCallbacksPerPoll;
		int32 HeldRepeats = 0;
		int32 FinalNeutrals = 0;
		bool bAnalogTimingValid = true;
		bool bFinalLevelsMatch = true;
		uint64 LastReturnCycles = 0;
		for (const FAnalogCallbackEvidence& Callback : AnalogCallbacks)
		{
			bAnalogTimingValid &= Callback.PollCycles != 0 && Callback.HandlerReturnCycles >= Callback.PollCycles
				&& Callback.HandlerReturnCycles >= LastReturnCycles && Callback.Key == FGamepadKeyNames::LeftAnalogX
				&& Callback.ScriptIdentity == TEXT("<uploaded>");
			LastReturnCycles = Callback.HandlerReturnCycles;
			HeldRepeats += Callback.bHeldRepeat ? 1 : 0;
			FinalNeutrals += Callback.bFinalNeutral ? 1 : 0;
			if (!Callback.bFinalNeutral)
			{
				++NonCleanupCallbacksPerPoll.FindOrAdd(Callback.PollCycles);
			}
			if (!Callback.bHeldRepeat && !Callback.bFinalNeutral)
			{
				ScriptSamples.Add(Callback);
			}

			const bool bMatchesScriptLevel = (FMath::IsNearlyEqual(Callback.ScriptTimeSeconds, 0.01) && FMath::IsNearlyEqual(Callback.Value, 0.25f))
				|| (FMath::IsNearlyEqual(Callback.ScriptTimeSeconds, 0.03) && FMath::IsNearlyEqual(Callback.Value, 0.5f))
				|| (FMath::IsNearlyEqual(Callback.ScriptTimeSeconds, 0.10) && FMath::IsNearlyEqual(Callback.Value, 0.75f))
				|| (FMath::IsNearlyEqual(Callback.ScriptTimeSeconds, 0.19) && FMath::IsNearlyZero(Callback.Value));
			bFinalLevelsMatch &= Callback.bFinalNeutral ? FMath::IsNearlyZero(Callback.Value) : bMatchesScriptLevel;
		}
		bool bOneNonCleanupCallbackPerPoll = true;
		for (const TPair<uint64, int32>& PollCount : NonCleanupCallbacksPerPoll)
		{
			bOneNonCleanupCallbackPerPoll &= PollCount.Value <= 1;
		}
		Test.TestTrue(TEXT("Mode 1 reports actual analog callbacks with script identity and cycles"), bAnalogTimingValid);
		Test.TestTrue(TEXT("Mode 1 emits at most one non-cleanup axis callback per poll"), bOneNonCleanupCallbackPerPoll);
		Test.TestTrue(TEXT("Mode 1 delivers the final due level for each poll"), bFinalLevelsMatch);
		// A late poll can skip the 0.5 level entirely. The controlled test requires that level and its repeat.
		Test.TestFalse(TEXT("Mode 1 sends the superseded value"), ScriptSamples.ContainsByPredicate([](const FAnalogCallbackEvidence& Callback)
		{
			return FMath::IsNearlyEqual(Callback.ScriptTimeSeconds, 0.03) && FMath::IsNearlyEqual(Callback.Value, 0.4f);
		}));
		Test.TestTrue(TEXT("Mode 1 delivers the final zero level"), !ScriptSamples.IsEmpty()
			&& FMath::IsNearlyEqual(ScriptSamples.Last().ScriptTimeSeconds, 0.19)
			&& FMath::IsNearlyZero(ScriptSamples.Last().Value));
		Test.TestEqual(TEXT("Each observed axis poll sends one sample or one repeat"), NonCleanupCallbacksPerPoll.Num(), ScriptSamples.Num() + HeldRepeats);
		Test.TestEqual(TEXT("Mode 1 sends one final neutral callback"), FinalNeutrals, 1);
		Test.TestTrue(TEXT("Mode 1 sends zero for its final neutral callback"), AnalogCallbacks.Num() > 0
			&& AnalogCallbacks.Last().bFinalNeutral && FMath::IsNearlyZero(AnalogCallbacks.Last().Value));

		int32 ButtonIndex = INDEX_NONE;
		for (int32 Index = 0; Index < CallbackEvidence.Num(); ++Index)
		{
			const FCallbackEvidence& Evidence = CallbackEvidence[Index];
			if (Evidence.Kind == FName(TEXT("ButtonDown")) && FMath::IsNearlyEqual(Evidence.ScriptTimeSeconds, 0.03))
			{
				ButtonIndex = Index;
				break;
			}
		}
		bool bButtonBeforeEqualTimeAnalog = false;
		if (ButtonIndex != INDEX_NONE)
		{
			for (int32 Index = ButtonIndex + 1; Index < CallbackEvidence.Num(); ++Index)
			{
				const FCallbackEvidence& Evidence = CallbackEvidence[Index];
				if ((Evidence.Kind == FName(TEXT("AnalogSample")) || Evidence.Kind == FName(TEXT("AnalogHeld")))
					&& Evidence.PollCycles == CallbackEvidence[ButtonIndex].PollCycles)
				{
					bButtonBeforeEqualTimeAnalog = true;
					break;
				}
			}
		}
		Test.TestTrue(TEXT("Mode 1 dispatches the equal-time button before its analog level"), bButtonBeforeEqualTimeAnalog);

		int32 AnalogReceipts = 0;
		bool bReceiptsMatchCallbacks = true;
		for (const FCallbackEvidence& Evidence : CallbackEvidence)
		{
			if (Evidence.Kind == FName(TEXT("AnalogSample")) || Evidence.Kind == FName(TEXT("AnalogHeld"))
				|| Evidence.Kind == FName(TEXT("AnalogNeutral")))
			{
				++AnalogReceipts;
			}
		}
		bReceiptsMatchCallbacks &= AnalogReceipts == AnalogCallbacks.Num() && AnalogLevels.Num() == AnalogCallbacks.Num();
		for (int32 Index = 0; bReceiptsMatchCallbacks && Index < AnalogLevels.Num(); ++Index)
		{
			bReceiptsMatchCallbacks &= FMath::IsNearlyEqual(AnalogLevels[Index], AnalogCallbacks[Index].Value);
		}
		Test.TestTrue(TEXT("Independent callback evidence records actual analog calls only"), bReceiptsMatchCallbacks);
	}

	static void VerifyMode2(FAutomationTestBase& Test, const TArray<FInputReplayEvent>& Events)
	{
		int32 KeyDown = 0;
		int32 KeyUp = 0;
		int32 RawMove = 0;
		int32 MouseDown = 0;
		int32 MouseUp = 0;
		int32 DoubleClick = 0;
		int32 Wheel = 0;
		TArray<bool> GameEdges;
		bool bOnlyExpectedEvents = true;
		TArray<FName> PlatformOrder;
		for (const FInputReplayEvent& Event : Events)
		{
			if (Event.Channel == EInputEventChannel::Platform)
			{
				if (Event.Payload.IsType<FInputEventKeyDown>())
				{
					PlatformOrder.Add(TEXT("KeyDown"));
				}
				else if (Event.Payload.IsType<FInputEventKeyUp>())
				{
					PlatformOrder.Add(TEXT("KeyUp"));
				}
				else if (Event.Payload.IsType<FInputEventRawMouseMove>())
				{
					PlatformOrder.Add(TEXT("RawMouseMove"));
				}
				else if (const FInputEventMouseDown* MouseDownEvent = Event.Payload.TryGet<FInputEventMouseDown>())
				{
					bOnlyExpectedEvents &= MouseDownEvent->Button == EMouseButtons::Left;
					PlatformOrder.Add(TEXT("MouseDown"));
				}
				else if (const FInputEventMouseUp* MouseUpEvent = Event.Payload.TryGet<FInputEventMouseUp>())
				{
					bOnlyExpectedEvents &= MouseUpEvent->Button == EMouseButtons::Left;
					PlatformOrder.Add(TEXT("MouseUp"));
				}
				else if (const FInputEventMouseDoubleClick* DoubleClickEvent = Event.Payload.TryGet<FInputEventMouseDoubleClick>())
				{
					bOnlyExpectedEvents &= DoubleClickEvent->Button == EMouseButtons::Left;
					PlatformOrder.Add(TEXT("DoubleClick"));
				}
				else if (const FInputEventMouseWheel* MouseWheel = Event.Payload.TryGet<FInputEventMouseWheel>())
				{
					bOnlyExpectedEvents &= FMath::IsNearlyEqual(MouseWheel->Delta, 1.0f);
					PlatformOrder.Add(TEXT("MouseWheel"));
				}
				else
				{
					bOnlyExpectedEvents = false;
				}
			}
			else if (const FInputEventControllerButton* Button = Event.Payload.TryGet<FInputEventControllerButton>())
			{
				bOnlyExpectedEvents &= Button->KeyName == FGamepadKeyNames::FaceButtonBottom && !Button->bRepeat;
				GameEdges.Add(Button->bPressed);
			}
			else
			{
				bOnlyExpectedEvents = false;
			}
			KeyDown += Event.Payload.IsType<FInputEventKeyDown>() ? 1 : 0;
			KeyUp += Event.Payload.IsType<FInputEventKeyUp>() ? 1 : 0;
			RawMove += Event.Payload.IsType<FInputEventRawMouseMove>() ? 1 : 0;
			MouseDown += Event.Payload.IsType<FInputEventMouseDown>() ? 1 : 0;
			MouseUp += Event.Payload.IsType<FInputEventMouseUp>() ? 1 : 0;
			DoubleClick += Event.Payload.IsType<FInputEventMouseDoubleClick>() ? 1 : 0;
			Wheel += Event.Payload.IsType<FInputEventMouseWheel>() ? 1 : 0;
		}
		Test.TestTrue(TEXT("Mode 2 rejects unexpected input contamination"), bOnlyExpectedEvents);
		Test.TestTrue(TEXT("Mode 2 delivers exactly two Game presses and their releases in order"),
			GameEdges == TArray<bool>{ true, false, true, false });
		Test.TestEqual(TEXT("Mode 2 receives the key press"), KeyDown, 1);
		Test.TestEqual(TEXT("Mode 2 receives the key release"), KeyUp, 1);
		Test.TestTrue(TEXT("Mode 2 preserves the key value"), Events.ContainsByPredicate([](const FInputReplayEvent& Event)
		{
			const FInputEventKeyDown* Key = Event.Payload.TryGet<FInputEventKeyDown>();
			return Key != nullptr && Key->KeyCode == INDEX_NONE && Key->CharacterCode == TEXT('A');
		}));
		Test.TestEqual(TEXT("Mode 2 receives one raw motion"), RawMove, 1);
		Test.TestTrue(TEXT("Mode 2 preserves raw motion values"), Events.ContainsByPredicate([](const FInputReplayEvent& Event)
		{
			const FInputEventRawMouseMove* Move = Event.Payload.TryGet<FInputEventRawMouseMove>();
			return Move != nullptr && Move->X == 4 && Move->Y == -2;
		}));
		Test.TestEqual(TEXT("Mode 2 receives two mouse presses"), MouseDown, 2);
		Test.TestEqual(TEXT("Mode 2 releases both presses and the double-click"), MouseUp, 3);
		Test.TestEqual(TEXT("Mode 2 receives one double-click"), DoubleClick, 1);
		Test.TestEqual(TEXT("Mode 2 receives one wheel event"), Wheel, 1);
		Test.TestTrue(TEXT("Mode 2 preserves left-click and wheel values"), Events.ContainsByPredicate([](const FInputReplayEvent& Event)
		{
			const FInputEventMouseDown* MouseDown = Event.Payload.TryGet<FInputEventMouseDown>();
			const FInputEventMouseDoubleClick* DoubleClick = Event.Payload.TryGet<FInputEventMouseDoubleClick>();
			const FInputEventMouseWheel* MouseWheel = Event.Payload.TryGet<FInputEventMouseWheel>();
			return (MouseDown != nullptr && MouseDown->Button == EMouseButtons::Left)
				|| (DoubleClick != nullptr && DoubleClick->Button == EMouseButtons::Left)
				|| (MouseWheel != nullptr && FMath::IsNearlyEqual(MouseWheel->Delta, 1.0f));
		}));
		Test.TestEqual(TEXT("Mode 2 keeps all Platform events"), PlatformOrder.Num(), 10);
		if (PlatformOrder.Num() == 10)
		{
			Test.TestTrue(TEXT("Mode 2 keeps the Platform stream in order"), PlatformOrder[0] == FName(TEXT("KeyDown"))
				&& PlatformOrder[1] == FName(TEXT("RawMouseMove")) && PlatformOrder[2] == FName(TEXT("KeyUp"))
				&& PlatformOrder[3] == FName(TEXT("MouseDown")) && PlatformOrder[4] == FName(TEXT("MouseUp"))
				&& PlatformOrder[5] == FName(TEXT("DoubleClick")) && PlatformOrder[6] == FName(TEXT("MouseUp"))
				&& PlatformOrder[7] == FName(TEXT("MouseWheel")) && PlatformOrder[8] == FName(TEXT("MouseDown"))
				&& PlatformOrder[9] == FName(TEXT("MouseUp")));
		}
	}

	static void VerifyMode2Fallback(FAutomationTestBase& Test, const TArray<FInputReplayEvent>& Events,
		const FScopedTargetWindowSequence& TargetWindows)
	{
		Test.TestEqual(TEXT("The fallback fixture has five Platform events"), Events.Num(), 5);
		Test.TestEqual(TEXT("The fallback resolves a fresh window for each click"), TargetWindows.GetResolutionCount(), 2);
		Test.TestTrue(TEXT("The fallback preserves the raw motion value"), Events.ContainsByPredicate([](const FInputReplayEvent& Event)
		{
			const FInputEventRawMouseMove* Move = Event.Payload.TryGet<FInputEventRawMouseMove>();
			return Move != nullptr && Move->X == 11 && Move->Y == -5;
		}));
		Test.TestTrue(TEXT("The fallback preserves the click position"), Events.ContainsByPredicate([](const FInputReplayEvent& Event)
		{
			const FInputEventMouseDown* Mouse = Event.Payload.TryGet<FInputEventMouseDown>();
			return Mouse != nullptr && Event.bHadWindow && Mouse->CursorPos.IsSet()
				&& Mouse->CursorPos.GetValue().Equals(FVector2D(137.0, 83.0));
		}));
		TArray<bool> ClickWindowStates;
		TArray<FVector2D> ClickPositions;
		for (const FInputReplayEvent& Event : Events)
		{
			if (const FInputEventMouseDown* Mouse = Event.Payload.TryGet<FInputEventMouseDown>())
			{
				ClickWindowStates.Add(Event.bHadWindow);
				if (Mouse->CursorPos.IsSet())
				{
					ClickPositions.Add(Mouse->CursorPos.GetValue());
				}
			}
		}
		Test.TestTrue(TEXT("Focus loss does not keep a stale window"), ClickWindowStates.Num() == 2
			&& ClickWindowStates[0] && !ClickWindowStates[1]);
		Test.TestTrue(TEXT("The fallback keeps both click positions"), ClickPositions.Num() == 2
			&& ClickPositions[0].Equals(FVector2D(137.0, 83.0)) && ClickPositions[1].Equals(FVector2D(159.0, 97.0)));
		int32 ReleaseCount = 0;
		TArray<FVector2D> ReleaseCursorSnapshots;
		for (const FInputReplayEvent& Event : Events)
		{
			if (Event.Payload.IsType<FInputEventMouseUp>())
			{
				++ReleaseCount;
				if (Event.CursorSnapshot.IsSet())
				{
					ReleaseCursorSnapshots.Add(Event.CursorSnapshot.GetValue());
				}
			}
		}
		Test.TestEqual(TEXT("The fallback records both mouse releases"), ReleaseCount, 2);
		if (!FInputThread::IsRunning())
		{
			Test.TestTrue(TEXT("The direct handler preserves the cursor position for both releases"), ReleaseCursorSnapshots.Num() == 2
				&& ReleaseCursorSnapshots[0].Equals(FVector2D(137.0, 83.0))
				&& ReleaseCursorSnapshots[1].Equals(FVector2D(159.0, 97.0)));
		}
		else
		{
			Test.TestTrue(TEXT("The pipeline source does not sample cursor positions for button releases"), ReleaseCursorSnapshots.IsEmpty());
		}
	}

	class FVerifyModeCommand final : public IAutomationLatentCommand
	{
	public:
		FVerifyModeCommand(FAutomationTestBase* InTest, int32 InMode, bool bInFallback, FString InPath,
			TSharedRef<FScopedReplayCVars> InSettings, TSharedRef<FScopedPollReceipt> InPollReceipt,
			TSharedPtr<FScopedCursorRestore> InCursorRestore, TSharedPtr<FScopedTargetWindowSequence> InTargetWindows)
			: Test(InTest), Mode(InMode), bFallback(bInFallback), Path(MoveTemp(InPath)), Settings(MoveTemp(InSettings)),
			PollReceipt(MoveTemp(InPollReceipt)), CursorRestore(MoveTemp(InCursorRestore)), TargetWindows(MoveTemp(InTargetWindows)),
			FinishAt(FPlatformTime::Seconds() + 1.5)
		{
		}

		virtual bool Update() override
		{
			if (FPlatformTime::Seconds() < FinishAt)
			{
				return false;
			}
			FInputReplayService& Service = FInputReplayService::Get();
			FString Message;
			Service.StopPlayback(Message);
			Service.StopRecording(Message);
			TArray<FInputReplayEvent> Events;
			if (Test->TestTrue(TEXT("The replay file can be read"), LoadRecordedEvents(Path, Events)))
			{
				if (Mode == 0)
				{
					VerifyMode0(*Test, Events);
				}
				if (Mode == 1)
				{
					VerifyMode1(*Test, Events, PollReceipt->Copy(), PollReceipt->CopyAnalogCallbacks(), PollReceipt->CopyCallbackEvidence());
				}
				if (Mode == 2 && bFallback)
				{
					VerifyMode2Fallback(*Test, Events, *TargetWindows);
				}
				if (Mode == 2 && !bFallback)
				{
					VerifyMode2(*Test, Events);
				}
			}
			if (Mode == 2 && !bFallback)
			{
				const TArray<TTuple<EInputEventChannel, FName, uint32, uint64>> Samples = PollReceipt->Copy();
				const uint32 GameThreadId = FPlatformTLS::GetCurrentThreadId();
				bool bReceiptCyclesValid = !Samples.IsEmpty();
				uint64 LastReceiptCycles = 0;
				for (const TTuple<EInputEventChannel, FName, uint32, uint64>& Sample : Samples)
				{
					bReceiptCyclesValid &= Sample.Get<3>() != 0 && Sample.Get<3>() >= LastReceiptCycles;
					LastReceiptCycles = Sample.Get<3>();
				}
				const bool bSawRawMove = Samples.ContainsByPredicate([](const TTuple<EInputEventChannel, FName, uint32, uint64>& Sample)
				{
					return Sample.Get<0>() == EInputEventChannel::Platform && Sample.Get<1>() == FName(TEXT("RawMouseMove"));
				});
				const bool bSawOffThreadRawMove = Samples.ContainsByPredicate([GameThreadId](const TTuple<EInputEventChannel, FName, uint32, uint64>& Sample)
				{
					return Sample.Get<0>() == EInputEventChannel::Platform && Sample.Get<1>() == FName(TEXT("RawMouseMove"))
						&& Sample.Get<2>() != GameThreadId;
				});
				const bool bSawMouseClick = Samples.ContainsByPredicate([](const TTuple<EInputEventChannel, FName, uint32, uint64>& Sample)
				{
					return Sample.Get<0>() == EInputEventChannel::Platform && Sample.Get<1>() == FName(TEXT("MouseDown"));
				});
				const bool bSawOffThreadMouseClick = Samples.ContainsByPredicate([GameThreadId](const TTuple<EInputEventChannel, FName, uint32, uint64>& Sample)
				{
					return Sample.Get<0>() == EInputEventChannel::Platform && Sample.Get<1>() == FName(TEXT("MouseDown"))
						&& Sample.Get<2>() != GameThreadId;
				});
				Test->TestTrue(TEXT("The observer records the callbacks in chronological order"), bReceiptCyclesValid);
				Test->TestTrue(TEXT("The poll consumer receives a raw motion sample"), bSawRawMove);
				Test->TestTrue(TEXT("The poll consumer receives a mouse click"), bSawMouseClick);
				// Keep the application policy for this trial. A pause or a top-up can route both samples to the game thread.
				IConsoleVariable* Pause = IConsoleManager::Get().FindConsoleVariable(TEXT("input.Thread.PauseAtGameThreadHz"));
				IConsoleVariable* TopUp = IConsoleManager::Get().FindConsoleVariable(TEXT("input.Thread.GameThreadTopUpPoll"));
				if (FInputThread::IsRunning() && Test->TestNotNull(TEXT("The pause setting exists"), Pause)
					&& Test->TestNotNull(TEXT("The top-up setting exists"), TopUp) && Pause->GetInt() == 0 && TopUp->GetInt() == 0)
				{
					Test->TestTrue(TEXT("Live raw motion reaches the handler off the game thread"), bSawOffThreadRawMove);
					Test->TestTrue(TEXT("Live mouse clicks reach the handler off the game thread"), bSawOffThreadMouseClick);
				}
			}
			if (bFallback)
			{
				Test->TestTrue(TEXT("Window and cursor events use the game-thread fallback"), PollReceipt->Copy().IsEmpty());
				Test->TestTrue(TEXT("Fallback dispatch uses the recorded cursor position"), CursorRestore->IsAtPosition(FVector2D(159.0, 97.0)));
				Test->TestTrue(TEXT("Fallback dispatch restores the original cursor position"), CursorRestore->Restore());
				TargetWindows.Reset();
			}
			Settings->Restore();
			Test->TestTrue(TEXT("The test restores the original values and priorities"), Settings->HasRestoredValuesAndPriority());
			IFileManager::Get().Delete(*Path);
			CursorRestore.Reset();
			return true;
		}

	private:
		FAutomationTestBase* Test;
		int32 Mode;
		bool bFallback;
		FString Path;
		TSharedRef<FScopedReplayCVars> Settings;
		TSharedRef<FScopedPollReceipt> PollReceipt;
		TSharedPtr<FScopedCursorRestore> CursorRestore;
		TSharedPtr<FScopedTargetWindowSequence> TargetWindows;
		double FinishAt;
	};

	class FVerifyStopCallbackCommand final : public IAutomationLatentCommand
	{
	public:
		FVerifyStopCallbackCommand(FAutomationTestBase* InTest, FString InPath, TSharedRef<FScopedReplayCVars> InSettings,
			TSharedRef<FScopedPollReceipt> InPollReceipt)
			: Test(InTest), Path(MoveTemp(InPath)), Settings(MoveTemp(InSettings)),
			PollReceipt(MoveTemp(InPollReceipt)), FinishAt(FPlatformTime::Seconds() + 1.0)
		{
		}

		virtual bool Update() override
		{
			if (FPlatformTime::Seconds() < FinishAt)
			{
				return false;
			}
			FInputReplayService& Service = FInputReplayService::Get();
			FString Message;
			Test->TestTrue(TEXT("The poll callback stops playback on the game thread"), PollReceipt->DidStopPlayback());
			Test->TestFalse(TEXT("The poll handler returns after playback stops"), PollReceipt->DidHandlerReturnAfterStop());
			Test->TestFalse(TEXT("Playback remains active"), Service.StopPlayback(Message));
			Service.StopRecording(Message);
			TArray<FInputReplayEvent> Events;
			if (Test->TestTrue(TEXT("The callback-stop recording can be read"), LoadRecordedEvents(Path, Events)))
			{
				int32 Presses = 0;
				int32 Releases = 0;
				for (const FInputReplayEvent& Event : Events)
				{
					if (const FInputEventControllerButton* Button = Event.Payload.TryGet<FInputEventControllerButton>())
					{
						Button->bPressed ? ++Presses : ++Releases;
					}
				}
				Test->TestEqual(TEXT("The callback records one held button press"), Presses, 1);
				Test->TestEqual(TEXT("The callback release occurs once"), Releases, 1);
			}
			Settings->Restore();
			Test->TestTrue(TEXT("The test restores the original values and priorities"), Settings->HasRestoredValuesAndPriority());
			IFileManager::Get().Delete(*Path);
			return true;
		}

	private:
		FAutomationTestBase* Test;
		FString Path;
		TSharedRef<FScopedReplayCVars> Settings;
		TSharedRef<FScopedPollReceipt> PollReceipt;
		double FinishAt;
	};

	static bool StartStopCallbackTest(FAutomationTestBase& Test)
	{
		if (!FInputReplayService::IsAvailable())
		{
			Test.AddError(TEXT("The input replay service is unavailable."));
			return false;
		}
		FInputReplayService& Service = FInputReplayService::Get();
		TSharedRef<FScopedReplayCVars> Settings = MakeShared<FScopedReplayCVars>();
		if (!Test.TestTrue(TEXT("The stop test starts in mode 1"), Settings->SetPlayback(1)))
		{
			return false;
		}
		TSharedRef<FScopedPollReceipt> PollReceipt = MakeShared<FScopedPollReceipt>(&Service);
		const FString FileName = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(),
			FString::Printf(TEXT("InputReplayDevicePollStop_%s.jsonl"), *FGuid::NewGuid().ToString(EGuidFormats::Digits))));
		FString Message;
		if (!Test.TestTrue(TEXT("The stop callback recorder starts"), Service.StartRecording(FileName, Message)))
		{
			IFileManager::Get().Delete(*FileName);
			return false;
		}
		const TArray<FInputReplayEvent> Events = { MakeButton(0.01, true), MakeAnalog(5.0, 0.5f) };
		if (!Test.TestTrue(TEXT("The callback-stop playback starts"), Service.StartPlaybackFromMemory(MakeBytes(Events), Message)))
		{
			Service.StopRecording(Message);
			IFileManager::Get().Delete(*FileName);
			return false;
		}
		FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FVerifyStopCallbackCommand>(&Test, FileName, Settings, PollReceipt));
		return true;
	}

	class FVerifyLoopCommand final : public IAutomationLatentCommand
	{
	public:
		FVerifyLoopCommand(FAutomationTestBase* InTest, int32 InMode, FString InPath, TSharedRef<FScopedReplayCVars> InSettings)
			: Test(InTest), Mode(InMode), Path(MoveTemp(InPath)), Settings(MoveTemp(InSettings)),
			FinishAt(FPlatformTime::Seconds() + 0.5)
		{
		}

		virtual bool Update() override
		{
			FInputReplayService& Service = FInputReplayService::Get();
			FString Message;
			if (!bStopped)
			{
				if (FPlatformTime::Seconds() < FinishAt)
				{
					return false;
				}
				Test->TestTrue(TEXT("Loop playback stops on request"), Service.StopPlayback(Message));
				bStopped = true;
				FinishAt = FPlatformTime::Seconds() + 0.1;
				return false;
			}

			if (FPlatformTime::Seconds() < FinishAt)
			{
				return false;
			}
			Service.StopRecording(Message);
			TArray<FInputReplayEvent> Events;
			if (Test->TestTrue(TEXT("The loop recording can be read"), LoadRecordedEvents(Path, Events)))
			{
				int32 PressCount = 0;
				int32 ReleaseCount = 0;
				for (const FInputReplayEvent& Event : Events)
				{
					if (Mode == 2)
					{
						if (const FInputEventControllerButton* Button = Event.Payload.TryGet<FInputEventControllerButton>())
						{
							Button->bPressed ? ++PressCount : ++ReleaseCount;
						}
					}
					else
					{
						PressCount += Event.Payload.IsType<FInputEventKeyDown>() ? 1 : 0;
						ReleaseCount += Event.Payload.IsType<FInputEventKeyUp>() ? 1 : 0;
					}
				}
				Test->TestTrue(TEXT("Loop playback repeats the input fixture"), PressCount > 1);
				Test->TestEqual(Mode == 2 ? TEXT("Mode 2 releases each held button") : TEXT("Mode 0 releases each key"), ReleaseCount, PressCount);
			}
			Settings->Restore();
			Test->TestTrue(TEXT("The test restores the original values and priorities"), Settings->HasRestoredValuesAndPriority());
			IFileManager::Get().Delete(*Path);
			return true;
		}

	private:
		FAutomationTestBase* Test;
		int32 Mode;
		FString Path;
		TSharedRef<FScopedReplayCVars> Settings;
		double FinishAt;
		bool bStopped = false;
	};

	static bool StartLoopTest(FAutomationTestBase& Test)
	{
		if (!FInputReplayService::IsAvailable())
		{
			Test.AddError(TEXT("The input replay service is unavailable."));
			return false;
		}
		FInputReplayService& Service = FInputReplayService::Get();
		TSharedRef<FScopedReplayCVars> Settings = MakeShared<FScopedReplayCVars>();
		if (!Test.TestTrue(TEXT("Loop playback settings take effect"), Settings->SetPlayback(0, true)))
		{
			return false;
		}
		FString Path;
		if (!StartRecordingAndPlayback(Test, MakeMode0Events(), Path, Service))
		{
			return false;
		}
		FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FVerifyLoopCommand>(&Test, 0, MoveTemp(Path), Settings));
		return true;
	}

	class FVerifyRestartCommand final : public IAutomationLatentCommand
	{
	public:
		FVerifyRestartCommand(FAutomationTestBase* InTest, FString InPath, TSharedRef<FScopedReplayCVars> InSettings)
			: Test(InTest), Path(MoveTemp(InPath)), Settings(MoveTemp(InSettings)),
			NextActionAt(FPlatformTime::Seconds() + 0.25)
		{
		}

		virtual bool Update() override
		{
			FInputReplayService& Service = FInputReplayService::Get();
			FString Message;
			if (Step == 0)
			{
				if (FPlatformTime::Seconds() < NextActionAt)
				{
					return false;
				}
				Test->TestTrue(TEXT("The mode 2 playback stops while holding a button"), Service.StopPlayback(Message));
				Test->TestTrue(TEXT("Mode 0 settings take effect"), Settings->SetPlayback(0));
				const TArray<FInputReplayEvent> GameOnly = { MakeKey(0.01, true), MakeKey(0.03, false) };
				if (!Test->TestTrue(TEXT("The mode 2 to mode 0 restart accepts an empty Game channel"),
					Service.StartPlaybackFromMemory(MakeBytes(GameOnly), Message)))
				{
					Finish();
					return true;
				}
				Step = 1;
				NextActionAt = FPlatformTime::Seconds() + 1.0;
				return false;
			}

			if (FPlatformTime::Seconds() < NextActionAt)
			{
				return false;
			}
			Test->TestFalse(TEXT("The second replay remains active"), Service.StopPlayback(Message));
			Service.StopRecording(Message);
			TArray<FInputReplayEvent> Events;
			if (Test->TestTrue(TEXT("The restart recording can be read"), LoadRecordedEvents(Path, Events)))
			{
				int32 ButtonPresses = 0;
				int32 ButtonReleases = 0;
				for (const FInputReplayEvent& Event : Events)
				{
					if (const FInputEventControllerButton* Button = Event.Payload.TryGet<FInputEventControllerButton>())
					{
						Button->bPressed ? ++ButtonPresses : ++ButtonReleases;
					}
				}
				Test->TestEqual(TEXT("Mode 2 delivers its held button press once"), ButtonPresses, 1);
				Test->TestEqual(TEXT("Mode 2 releases the held button once"), ButtonReleases, 1);
				Test->TestEqual(TEXT("The two runs deliver four events"), Events.Num(), 4);
				// The recorder drains each channel separately. The controlled test checks the order across channels.
				TArray<bool> GameEdges;
				TArray<bool> PlatformEdges;
				for (const FInputReplayEvent& Event : Events)
				{
					if (const FInputEventControllerButton* Button = Event.Payload.TryGet<FInputEventControllerButton>())
					{
						GameEdges.Add(Button->bPressed);
					}
					else if (Event.Payload.IsType<FInputEventKeyDown>() || Event.Payload.IsType<FInputEventKeyUp>())
					{
						PlatformEdges.Add(Event.Payload.IsType<FInputEventKeyDown>());
					}
				}
				Test->TestTrue(TEXT("Each channel sends one press followed by one release"),
					GameEdges == TArray<bool>{ true, false } && PlatformEdges == TArray<bool>{ true, false });
			}
			Finish();
			return true;
		}

	private:
		void Finish()
		{
			FInputReplayService& Service = FInputReplayService::Get();
			FString Message;
			Service.StopPlayback(Message);
			Service.StopRecording(Message);
			Settings->Restore();
			Test->TestTrue(TEXT("The test restores the original values and priorities"), Settings->HasRestoredValuesAndPriority());
			IFileManager::Get().Delete(*Path);
		}

		FAutomationTestBase* Test;
		FString Path;
		TSharedRef<FScopedReplayCVars> Settings;
		double NextActionAt;
		int32 Step = 0;
	};

	static bool StartMode2LoopTest(FAutomationTestBase& Test)
	{
		if (!FInputReplayService::IsAvailable())
		{
			Test.AddError(TEXT("The input replay service is unavailable."));
			return false;
		}
		FInputReplayService& Service = FInputReplayService::Get();
		TSharedRef<FScopedReplayCVars> Settings = MakeShared<FScopedReplayCVars>();
		if (!Test.TestTrue(TEXT("The test enables the loop in mode 2"), Settings->SetPlayback(2, true)))
		{
			return false;
		}
		FString Path;
		if (!StartRecordingAndPlayback(Test, { MakeButton(0.01, true) }, Path, Service))
		{
			return false;
		}
		FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FVerifyLoopCommand>(&Test, 2, MoveTemp(Path), Settings));
		return true;
	}

	static bool StartRestartTest(FAutomationTestBase& Test)
	{
		if (!FInputReplayService::IsAvailable())
		{
			Test.AddError(TEXT("The input replay service is unavailable."));
			return false;
		}
		FInputReplayService& Service = FInputReplayService::Get();
		TSharedRef<FScopedReplayCVars> Settings = MakeShared<FScopedReplayCVars>();
		if (!Test.TestTrue(TEXT("The restart test starts in mode 2"), Settings->SetPlayback(2)))
		{
			return false;
		}
		const FString FileName = FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(),
			FString::Printf(TEXT("InputReplayDevicePollRestart_%s.jsonl"), *FGuid::NewGuid().ToString(EGuidFormats::Digits))));
		FString Message;
		if (!Test.TestTrue(TEXT("The restart recorder starts"), Service.StartRecording(FileName, Message)))
		{
			IFileManager::Get().Delete(*FileName);
			return false;
		}
		const TArray<FInputReplayEvent> FirstPlayback = { MakeButton(0.01, true), MakeButton(5.0, false) };
		if (!Test.TestTrue(TEXT("The first poll playback starts"), Service.StartPlaybackFromMemory(MakeBytes(FirstPlayback), Message)))
		{
			Service.StopRecording(Message);
			IFileManager::Get().Delete(*FileName);
			return false;
		}
		FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FVerifyRestartCommand>(&Test, FileName, Settings));
		return true;
	}

	class FInputThreadToggleTestBase : public FAutomationTestBase
	{
	public:
		using FAutomationTestBase::FAutomationTestBase;

		virtual bool CanRunInEnvironment(const FString& TestParams, FString* OutReason, bool* OutWarn) const override
		{
			const bool bSupportsThread = FPlatformProcess::SupportsMultithreading() && FPlatformMisc::AllowInputThread();
			// After this check, the automation framework runs the test in unattended mode.
			const bool bAllowsInput = FApp::CanEverRender() && !IsRunningCommandlet() && FApp::AllowUnattendedInput();
			const bool bAllowHeadless = FParse::Param(FCommandLine::Get(), TEXT("AllowHeadlessInputThread"));
			if (bSupportsThread && (bAllowsInput || bAllowHeadless))
			{
				return true;
			}

			if (OutReason)
			{
				*OutReason = bSupportsThread
					? TEXT("Use -UnattendedInput in a session that can render or -AllowHeadlessInputThread in a non-shipping build.")
					: TEXT("This host does not support the input thread.");
			}
			if (OutWarn)
			{
				*OutWarn = false;
			}
			return false;
		}
	};

	class FVerifyInputThreadToggleCommand final : public IAutomationLatentCommand
	{
	public:
		FVerifyInputThreadToggleCommand(FAutomationTestBase* InTest, bool bInOriginalRunning,
			TSharedRef<FScopedReplayCVars> InSettings, TSharedRef<FScopedPollReceipt> InPollReceipt)
			: Test(InTest), bOriginalRunning(bInOriginalRunning), Settings(MoveTemp(InSettings)),
			PollReceipt(MoveTemp(InPollReceipt)), FinishAt(FPlatformTime::Seconds() + 2.0)
		{
		}

		virtual bool Update() override
		{
			const auto Samples = PollReceipt->Copy();
			if (!bSwitched && Samples.Num() == 2)
			{
				if (!Settings->Set(TEXT("input.UseInputThread"), bOriginalRunning ? TEXT("0") : TEXT("1"))
					|| FInputThread::IsRunning() == bOriginalRunning)
				{
					Test->AddError(TEXT("The input thread did not change state while both inputs were held."));
					Finish();
					return true;
				}
				bSwitched = true;
				return false;
			}
			if (FPlatformTime::Seconds() < FinishAt)
			{
				return false;
			}

			const auto GameEdges = PollReceipt->CopyCallbackEvidence();
			Test->TestTrue(TEXT("The test changes the input thread state between the presses and releases"), bSwitched);
			Test->TestTrue(TEXT("The gamepad button sends one press and one release"), GameEdges.Num() == 2
				&& GameEdges[0].Kind == TEXT("ButtonDown") && GameEdges[1].Kind == TEXT("ButtonUp"));
			const uint32 GameThread = FPlatformTLS::GetCurrentThreadId();
			Test->TestTrue(TEXT("Both channels change threads after their presses"), Samples.Num() == 4
				&& Samples[0].Get<0>() == EInputEventChannel::Platform && Samples[0].Get<1>() == TEXT("KeyDown")
				&& Samples[1].Get<0>() == EInputEventChannel::Game && Samples[1].Get<1>() == TEXT("ControllerButton")
				&& Samples[2].Get<0>() == EInputEventChannel::Platform && Samples[2].Get<1>() == TEXT("KeyUp")
				&& Samples[3].Get<0>() == EInputEventChannel::Game && Samples[3].Get<1>() == TEXT("ControllerButton")
				&& (Samples[0].Get<2>() != GameThread) == bOriginalRunning
				&& (Samples[1].Get<2>() != GameThread) == bOriginalRunning
				&& (Samples[2].Get<2>() == GameThread) == bOriginalRunning
				&& (Samples[3].Get<2>() == GameThread) == bOriginalRunning);
			Finish();
			return true;
		}

	private:
		void Finish()
		{
			FString Message;
			FInputReplayService::Get().StopPlayback(Message);
			Settings->Restore();
			Test->TestTrue(TEXT("The test restores all settings"), Settings->HasRestoredValuesAndPriority());
			Test->TestEqual(TEXT("The input thread returns to its original state"), FInputThread::IsRunning(), bOriginalRunning);
		}

		FAutomationTestBase* Test;
		bool bOriginalRunning;
		TSharedRef<FScopedReplayCVars> Settings;
		TSharedRef<FScopedPollReceipt> PollReceipt;
		double FinishAt;
		bool bSwitched = false;
	};

	static bool StartInputThreadToggleTest(FAutomationTestBase& Test)
	{
		if (!FInputReplayService::IsAvailable())
		{
			Test.AddError(TEXT("The input replay service is unavailable."));
			return false;
		}
		const bool bOriginalRunning = FInputThread::IsRunning();
		TSharedRef<FScopedReplayCVars> Settings = MakeShared<FScopedReplayCVars>();
		if (!Test.TestTrue(TEXT("The thread test starts in mode 2"), Settings->SetPlayback(2)
			&& Settings->Set(TEXT("input.Thread.PauseAtGameThreadHz"), TEXT("0"))
			&& Settings->Set(TEXT("input.Thread.GameThreadTopUpPoll"), TEXT("0"))))
		{
			return false;
		}
		// An input thread change replaces the handler. Observe callbacks without a recorder wrapper.
		TSharedRef<FScopedPollReceipt> PollReceipt = MakeShared<FScopedPollReceipt>();
		const TArray<FInputReplayEvent> Events = { MakeKey(0.05, true), MakeButton(0.1, true), MakeKey(0.8, false), MakeButton(0.9, false) };
		FString Message;
		if (!Test.TestTrue(TEXT("Both channels start"), FInputReplayService::Get().StartPlaybackFromMemory(MakeBytes(Events), Message)))
		{
			return false;
		}
		FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FVerifyInputThreadToggleCommand>(
			&Test, bOriginalRunning, Settings, PollReceipt));
		return true;
	}

	static bool StartModeTest(FAutomationTestBase& Test, int32 Mode, const TArray<FInputReplayEvent>& Events, bool bFallback = false)
	{
		if (!FInputReplayService::IsAvailable())
		{
			Test.AddError(TEXT("The input replay service is unavailable."));
			return false;
		}
		FInputReplayService& Service = FInputReplayService::Get();
		TSharedRef<FScopedReplayCVars> Settings = MakeShared<FScopedReplayCVars>();
		if (!Test.TestTrue(TEXT("The replay settings accept the test values"), Settings->SetPlayback(Mode)))
		{
			return false;
		}
		IConsoleVariable* ModeCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Input.Replay.InjectAtDevicePoll"));
		if (!Test.TestNotNull(TEXT("The console variable for the device mode exists"), ModeCVar)
			|| !Test.TestEqual(TEXT("The effective device-poll mode matches the fixture"), ModeCVar->GetInt(), Mode))
		{
			return false;
		}
		TSharedRef<FScopedPollReceipt> PollReceipt = MakeShared<FScopedPollReceipt>();
		TSharedPtr<FScopedCursorRestore> CursorRestore;
		TSharedPtr<FScopedTargetWindowSequence> TargetWindows;
		if (bFallback)
		{
			TargetWindows = MakeShared<FScopedTargetWindowSequence>();
			if (!Test.TestTrue(TEXT("The focus-loss fixture has an active window"), TargetWindows->HasTargetWindow()))
			{
				return false;
			}
			CursorRestore = MakeShared<FScopedCursorRestore>();
			if (!Test.TestTrue(TEXT("The cursor can move for the fallback fixture"), CursorRestore->SetTestPosition(FVector2D(21.0, 37.0))))
			{
				return false;
			}
		}
		FString Path;
		if (!StartRecordingAndPlayback(Test, Events, Path, Service))
		{
			return false;
		}
		FAutomationTestFramework::Get().EnqueueLatentCommand(MakeShared<FVerifyModeCommand>(&Test, Mode, bFallback, MoveTemp(Path),
			Settings, PollReceipt, CursorRestore, TargetWindows));
		return true;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayControlledAnalogTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.ControlledAnalog",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayControlledAnalogTest::RunTest(const FString& Parameters)
{
	using namespace UE::InputReplay::DevicePollTest;
	FControlledPlayback Replay;
	if (!TestTrue(TEXT("Mode 1 starts with the controlled clock"), Replay.Start(MakeMode1Events(), 1)))
	{
		return false;
	}
	Replay.Poll(0.011);
	Replay.Poll(0.031);
	Replay.Poll(0.050);
	TestTrue(TEXT("The button precedes the last equal-time level and the next poll repeats it"),
		Replay.Handler->Calls == TArray<FName>{ TEXT("Level"), TEXT("Press"), TEXT("Level"), TEXT("Level") }
		&& Replay.Handler->Levels == TArray<float>{ 0.25f, 0.5f, 0.5f });
	Replay.Poll(0.15);
	Replay.Poll(0.29);
	TestTrue(TEXT("The device sends one level per poll and one final neutral"),
		Replay.Handler->Levels == TArray<float>{ 0.25f, 0.5f, 0.5f, 0.75f, 0.0f, 0.0f });
	TestTrue(TEXT("All gamepad callbacks use the Game channel"), Replay.Handler->bCorrectChannels);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayNestedReleaseTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.NestedReleaseRestart",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayNestedReleaseTest::RunTest(const FString& Parameters)
{
	using namespace UE::InputReplay::DevicePollTest;
	for (const bool bExplicitStop : { false, true })
	{
		FControlledPlayback Replay;
		bool bNestedLoad = false;
		bool bNestedStart = false;
		Replay.Handler->OnRelease = [&]()
		{
			Replay.Player.Stop();
			FString Error;
			FInputReplayPlayer::FPlaybackOptions Options;
			bNestedLoad = Replay.Player.LoadFromContent(MakeContent({ MakeRawMove(0.0, 99, 0) }), TEXT("Nested"), Options, Error);
			bNestedStart = Replay.Player.StartLoaded(Error);
		};
		TArray<FInputReplayEvent> Events = { MakeButton(0.0, true) };
		if (bExplicitStop)
		{
			Events.Add(MakeButton(1.0, false));
		}
		if (!TestTrue(TEXT("The first replay starts"), Replay.Start(Events)))
		{
			return false;
		}
		Replay.Poll(0.01);
		if (bExplicitStop)
		{
			Replay.Player.Stop();
		}
		TestFalse(TEXT("The release handler replaces the loaded script"), bNestedLoad);
		TestFalse(TEXT("The release handler starts a replay"), bNestedStart);
		TestEqual(TEXT("The first script keeps its identity"), Replay.Player.GetFilePath(), FString(TEXT("Controlled")));
		if (!TestTrue(TEXT("The next request starts after the release"), Replay.Start({ MakeRawMove(0.1, 42, 0) }, 2, TEXT("Next"))))
		{
			return false;
		}
		Replay.Player.Tick();
		Replay.Poll(0.2);
		Replay.Poll(2.0);
		TestEqual(TEXT("The next script keeps its identity"), Replay.Player.GetFilePath(), FString(TEXT("Next")));
		TestTrue(TEXT("The device releases once before the next script sends motion"),
			Replay.Handler->Calls == TArray<FName>{ TEXT("Press"), TEXT("Release"), TEXT("Motion") }
			&& Replay.Handler->RawValues == TArray<int32>{ 42 } && Replay.Handler->bCorrectChannels);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayFinalAnalogStopTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.FinalAnalogStop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayFinalAnalogStopTest::RunTest(const FString& Parameters)
{
	using namespace UE::InputReplay::DevicePollTest;
	FControlledPlayback Replay;
	FInputReplayEvent SecondAxis = MakeAnalog(0.0, 0.75f);
	SecondAxis.Payload.TryGet<FInputEventControllerAnalog>()->KeyName = FGamepadKeyNames::LeftAnalogY;
	bool bRestarted = false;
	Replay.Handler->OnLevel = [&]()
	{
		Replay.Player.Stop();
		bRestarted = Replay.Start({ MakeRawMove(0.0, 27, 0) }, 2, TEXT("Replacement"));
	};
	if (!TestTrue(TEXT("The two-axis replay starts"), Replay.Start({ MakeButton(0.0, true), MakeAnalog(0.0, 0.5f), SecondAxis })))
	{
		return false;
	}
	Replay.Poll(0.1);
	Replay.Poll(0.2);
	TestTrue(TEXT("The first axis callback can stop and restart playback"), bRestarted);
	TestTrue(TEXT("The old replay sends no second level and releases all inputs before the new motion"),
		Replay.Handler->Calls == TArray<FName>{ TEXT("Press"), TEXT("Level"), TEXT("Release"), TEXT("Neutral"), TEXT("Neutral"), TEXT("Motion") }
		&& Replay.Handler->NeutralAxes.Contains(FGamepadKeyNames::LeftAnalogX)
		&& Replay.Handler->NeutralAxes.Contains(FGamepadKeyNames::LeftAnalogY)
		&& Replay.Handler->RawValues == TArray<int32>{ 27 } && Replay.Handler->bCorrectChannels);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayMixedChannelTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.MixedChannelEnd",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayMixedChannelTest::RunTest(const FString& Parameters)
{
	using namespace UE::InputReplay::DevicePollTest;
	for (const bool bPlatformLast : { false, true })
	{
		FControlledPlayback Replay;
		const FInputReplayEvent FinalRelease = bPlatformLast ? MakeMouseButton(0.2, false) : MakeButton(0.2, false);
		if (!TestTrue(TEXT("Both channels start"), Replay.Start({ MakeMouseButton(0.0, true), MakeButton(0.1, true), FinalRelease })))
		{
			return false;
		}
		Replay.Poll(0.15);
		TestTrue(TEXT("Both inputs stay held until the final channel ends"),
			Replay.Handler->Calls == TArray<FName>{ TEXT("Click"), TEXT("Press") });
		Replay.Poll(0.25);
		Replay.Poll(0.30);
		const FName First = bPlatformLast ? TEXT("Up") : TEXT("Release");
		const FName Last = bPlatformLast ? TEXT("Release") : TEXT("Up");
		TestTrue(TEXT("Each release uses its own channel after the last explicit edge"),
			Replay.Handler->Calls == TArray<FName>{ TEXT("Click"), TEXT("Press"), First, Last } && Replay.Handler->bCorrectChannels);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayPollWindowTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.PlatformOnlyWindow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayPollWindowTest::RunTest(const FString& Parameters)
{
	using namespace UE::InputReplay::DevicePollTest;
	FScopedTargetWindowSequence Windows;
	FControlledPlayback Replay;
	FInputReplayEvent Click = MakeMouseButton(0.0, true);
	Click.bHadWindow = true;
	FInputReplayEvent LaterClick = Click;
	LaterClick.TimeSeconds = 0.3;
	if (!TestTrue(TEXT("The test has an active window"), Windows.HasTargetWindow())
		|| !TestTrue(TEXT("Mode 2 starts with an empty Game channel"),
			Replay.Start({ Click, MakeMouseButton(0.1, false), LaterClick, MakeMouseButton(0.4, false) })))
	{
		return false;
	}
	Replay.Poll(0.15);
	Replay.Player.Tick();
	Replay.Poll(0.45);
	TestTrue(TEXT("The second click uses no stale window after focus loss"),
		Replay.Handler->HasWindow == TArray<bool>{ true, false } && Windows.GetResolutionCount() == 2);
	TestTrue(TEXT("The Platform channel delivers both pairs once"),
		Replay.Handler->Calls == TArray<FName>{ TEXT("Click"), TEXT("Up"), TEXT("Click"), TEXT("Up") } && Replay.Handler->bCorrectChannels);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayDevicePollMode0Test,
	"PlayerInputDebugger.InputReplay.DevicePoll.Mode0",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayDevicePollMode0Test::RunTest(const FString& Parameters)
{
	return UE::InputReplay::DevicePollTest::StartModeTest(*this, 0, UE::InputReplay::DevicePollTest::MakeMode0Events());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayDevicePollMode1Test,
	"PlayerInputDebugger.InputReplay.DevicePoll.Mode1",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayDevicePollMode1Test::RunTest(const FString& Parameters)
{
	return UE::InputReplay::DevicePollTest::StartModeTest(*this, 1, UE::InputReplay::DevicePollTest::MakeMode1Events());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayDevicePollMode2Test,
	"PlayerInputDebugger.InputReplay.DevicePoll.Mode2",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayDevicePollMode2Test::RunTest(const FString& Parameters)
{
	return UE::InputReplay::DevicePollTest::StartModeTest(*this, 2, UE::InputReplay::DevicePollTest::MakeMode2Events());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayDevicePollSynchronousStopTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.SynchronousStopInsideHandler",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayDevicePollSynchronousStopTest::RunTest(const FString& Parameters)
{
	TArray<bool> Edges;
	TestTrue(TEXT("The direct poll handler completes after synchronous stop"),
		UE::InputReplay::Private::RunDevicePollSynchronousStopTest(Edges));
	TestEqual(TEXT("Synchronous stop emits one press and one release"), Edges.Num(), 2);
	TestTrue(TEXT("The stopped generation emits no stale edge"), Edges.Num() == 2 && Edges[0] && !Edges[1]);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayDevicePollStopCallbackTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.StopFromPollCallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayDevicePollStopCallbackTest::RunTest(const FString& Parameters)
{
	return UE::InputReplay::DevicePollTest::StartStopCallbackTest(*this);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FInputReplayDevicePollThreadToggleTest, UE::InputReplay::DevicePollTest::FInputThreadToggleTestBase,
	"PlayerInputDebugger.InputReplay.DevicePoll.ToggleInputThreadWhileHeld",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayDevicePollThreadToggleTest::RunTest(const FString& Parameters)
{
	return UE::InputReplay::DevicePollTest::StartInputThreadToggleTest(*this);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayDevicePollLoopTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.Loop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayDevicePollLoopTest::RunTest(const FString& Parameters)
{
	return UE::InputReplay::DevicePollTest::StartLoopTest(*this);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayDevicePollMode2LoopTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.Mode2LoopEmptyPlatform",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayDevicePollMode2LoopTest::RunTest(const FString& Parameters)
{
	return UE::InputReplay::DevicePollTest::StartMode2LoopTest(*this);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayDevicePollRestartTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.Mode2ToMode0Release",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayDevicePollRestartTest::RunTest(const FString& Parameters)
{
	return UE::InputReplay::DevicePollTest::StartRestartTest(*this);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayDevicePollMode2FallbackTest,
	"PlayerInputDebugger.InputReplay.DevicePoll.Mode2LiveCursorFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayDevicePollMode2FallbackTest::RunTest(const FString& Parameters)
{
	return UE::InputReplay::DevicePollTest::StartModeTest(*this, 2, UE::InputReplay::DevicePollTest::MakeMode2FallbackEvents(), true);
}

#endif // WITH_DEV_AUTOMATION_TESTS
