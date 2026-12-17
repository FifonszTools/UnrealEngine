// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Ticker.h"
#include "GenericPlatform/GenericPlatformInputPump.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "InputReplayLog.h"
#include "InputReplaySerialization.h"
#include "InputReplayService.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"

/**
 * Regression guard: in stream-to-requester mode the recorder opens NO file, so
 * stopping it must not dereference the (null) file writer. This exact path
 * crashed the game thread on a console client (SIGSEGV, null read) before the
 * FileWriter guard in FInputReplayRecorder::Stop.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayStreamStopTest,
	"PlayerInputDebugger.InputReplay.StreamModeStartStop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayStreamStopTest::RunTest(const FString& Parameters)
{
	if (!FInputReplayService::IsAvailable())
	{
		AddError(TEXT("The input replay service is unavailable."));
		return false;
	}

	FInputReplayService& Service = FInputReplayService::Get();

	FInputReplayStartOptions Options;
	Options.bStreamToRequester = true;

	FString Message;
	if (!TestTrue(TEXT("Stream-mode recording starts (no file opened)"), Service.StartRecording(TEXT("StreamStopTest"), Message, Options)))
	{
		return false;
	}

	// The crash was here: stopping a file-less recording dereferenced a null
	// TUniquePtr<FArchive>. This must simply succeed.
	TestTrue(TEXT("Stream-mode recording stops without crashing"), Service.StopRecording(Message));
	return true;
}

/**
 * Guards that a recording can be played back from IN-MEMORY bytes with no file
 * on disk - the path the tool's upload uses so a console (read-only disk) can
 * replay a local file. Builds a synthetic recording, plays it from memory, and
 * stops it; a disk-dependent path would have failed to start here.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayMemoryPlaybackTest,
	"PlayerInputDebugger.InputReplay.MemoryPlayback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

bool FInputReplayMemoryPlaybackTest::RunTest(const FString& Parameters)
{
	using namespace UE::InputReplay;

	if (!FInputReplayService::IsAvailable())
	{
		AddError(TEXT("The input replay service is unavailable."));
		return false;
	}

	auto MakeButton = [](double Time, bool bPressed)
	{
		FInputReplayEvent Event;
		Event.TimeSeconds = Time;
		Event.Channel = EInputEventChannel::Game;
		FInputEventControllerButton Button;
		Button.KeyName = FGamepadKeyNames::FaceButtonBottom;
		Button.bPressed = bPressed;
		Event.Payload.Set<FInputEventControllerButton>(Button);
		return Event;
	};

	FInputReplayFileHeader Header;
	Header.BuildVersion = TEXT("MemTest");
	FString Content = HeaderToJsonLine(Header) + LINE_TERMINATOR;
	Content += EventToJsonLine(MakeButton(0.00, true)) + LINE_TERMINATOR;
	Content += EventToJsonLine(MakeButton(0.02, false)) + LINE_TERMINATOR;

	TArray<uint8> Bytes;
	{
		const FTCHARToUTF8 Utf8(*Content);
		Bytes.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
	}

	FInputReplayService& Service = FInputReplayService::Get();

	FString Message;
	if (!TestTrue(TEXT("Playback from memory starts (no file on disk)"), Service.StartPlaybackFromMemory(Bytes, Message)))
	{
		return false;
	}

	FString StopMessage;
	Service.StopPlayback(StopMessage);
	return true;
}

/**
 * End-to-end fidelity check: record WHILE playing a synthetic file, then
 * verify the new recording contains the injected events. Exercises the whole
 * loop - file parse, timeline dispatch into the live message handler, the
 * recording tap observing the injected events, and the streamed JSONL write.
 *
 * Runs in whatever input-thread mode the process is in: with the thread off
 * (headless/unattended) the recorder's handler wrapper sees the synchronous
 * dispatch; with it on, the pump proxy fans injected events to the recording
 * consumers. Uses gamepad + raw-mouse events only, so a headless editor has
 * nothing bound to them.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FInputReplayEchoTest,
	"PlayerInputDebugger.InputReplay.EchoRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

namespace UE::InputReplay::EchoTest
{
	static FString InputFilePath()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("InputReplayEcho_Source.jsonl")));
	}

	static FString OutputFilePath()
	{
		return FPaths::ConvertRelativePathToFull(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("InputReplayEcho_Recorded.jsonl")));
	}

	class FScopedPlaybackCVars
	{
	public:
		FScopedPlaybackCVars()
			: Tag(*FGuid::NewGuid().ToString(EGuidFormats::Digits))
		{
		}

		~FScopedPlaybackCVars()
		{
			Restore();
		}

		bool SetPlayback()
		{
			if (!Set(TEXT("Input.Replay.Loop"), TEXT("0"))
				|| !Set(TEXT("Input.Replay.TimeScale"), TEXT("1"))
				|| !Set(TEXT("Input.Replay.InjectAtDevicePoll"), TEXT("0")))
			{
				return false;
			}

			IConsoleVariable* LoopCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Input.Replay.Loop"));
			IConsoleVariable* TimeScaleCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Input.Replay.TimeScale"));
			IConsoleVariable* DevicePollCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Input.Replay.InjectAtDevicePoll"));
			return LoopCVar != nullptr && TimeScaleCVar != nullptr && DevicePollCVar != nullptr
				&& !LoopCVar->GetBool() && FMath::IsNearlyEqual(TimeScaleCVar->GetFloat(), 1.0f) && DevicePollCVar->GetInt() == 0;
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
				Saved[Index].Variable->Unset(ECVF_SetByTemp, Tag);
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

		bool Set(const TCHAR* Name, const TCHAR* Value)
		{
			IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(Name);
			if (Variable == nullptr)
			{
				return false;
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

			Variable->Set(Value, ECVF_SetByTemp, Tag);
			return static_cast<EConsoleVariableFlags>(Variable->GetFlags() & ECVF_SetByMask) == ECVF_SetByTemp;
		}

		TArray<FSavedValue> Saved;
		FName Tag;
		bool bRestored = false;
	};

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

	static FInputReplayEvent MakeRawMouseMove(double Time, int32 X, int32 Y)
	{
		FInputReplayEvent Event;
		Event.TimeSeconds = Time;
		Event.Channel = EInputEventChannel::Platform;
		FInputEventRawMouseMove Move;
		Move.X = X;
		Move.Y = Y;
		Event.Payload.Set<FInputEventRawMouseMove>(Move);
		return Event;
	}
} // namespace UE::InputReplay::EchoTest

/**
 * Waits out the playback span (the aggregate status reports Recording while
 * both run, so playback completion is time-bounded rather than polled), then
 * finalizes both sessions and verifies the echoed recording.
 */
class FInputReplayEchoVerifyCommand final : public IAutomationLatentCommand
{
public:
	FInputReplayEchoVerifyCommand(FAutomationTestBase* InTest, TSharedRef<UE::InputReplay::EchoTest::FScopedPlaybackCVars> InSettings)
		: Test(InTest)
		, FinishAt(FPlatformTime::Seconds() + 1.5)
		, Settings(MoveTemp(InSettings))
	{
	}

	virtual bool Update() override;

private:
	FAutomationTestBase* Test;

	double FinishAt;

	TSharedRef<UE::InputReplay::EchoTest::FScopedPlaybackCVars> Settings;
};

bool FInputReplayEchoVerifyCommand::Update()
{
	using namespace UE::InputReplay;

	if (FPlatformTime::Seconds() < FinishAt)
	{
		return false;
	}

	FInputReplayService& Service = FInputReplayService::Get();

	FString Message;
	Service.StopPlayback(Message);
	Service.StopRecording(Message);

	// Restore the settings before the next check can return.
	Settings->Restore();
	Test->TestTrue(TEXT("The test restores the original values and priorities"), Settings->HasRestoredValuesAndPriority());

	TArray<FString> Lines;
	if (!FFileHelper::LoadFileToStringArray(Lines, *EchoTest::OutputFilePath()))
	{
		Test->AddError(TEXT("Echo recording file could not be read back."));
		IFileManager::Get().Delete(*EchoTest::InputFilePath());
		IFileManager::Get().Delete(*EchoTest::OutputFilePath());
		return true;
	}

	int32 AnalogCount = 0;
	int32 PressCount = 0;
	int32 ReleaseCount = 0;
	int32 RawMoveCount = 0;
	int32 ParsedEventCount = 0;
	double LastTime = -1.0;
	bool bTimesMonotonic = true;

	for (const FString& Line : Lines)
	{
		FInputReplayEvent Event;
		if (!UE::InputReplay::TryParseEventLine(Line, Event))
		{
			continue;
		}

		++ParsedEventCount;
		if (Event.TimeSeconds < LastTime)
		{
			bTimesMonotonic = false;
		}
		LastTime = Event.TimeSeconds;

		if (const FInputEventControllerAnalog* Analog = Event.Payload.TryGet<FInputEventControllerAnalog>())
		{
			if (Analog->KeyName == FGamepadKeyNames::LeftAnalogX && FMath::IsNearlyEqual(Analog->AnalogValue, 0.5f))
			{
				++AnalogCount;
			}
		}
		else if (const FInputEventControllerButton* Button = Event.Payload.TryGet<FInputEventControllerButton>())
		{
			if (Button->KeyName == FGamepadKeyNames::FaceButtonBottom)
			{
				(Button->bPressed ? PressCount : ReleaseCount)++;
			}
		}
		else if (const FInputEventRawMouseMove* Move = Event.Payload.TryGet<FInputEventRawMouseMove>())
		{
			if (Move->X == 7 && Move->Y == -3)
			{
				++RawMoveCount;
			}
		}
	}

	Test->TestEqual(TEXT("Injected analog sample was recorded"), AnalogCount, 1);
	Test->TestEqual(TEXT("Injected button press was recorded"), PressCount, 1);
	Test->TestEqual(TEXT("Injected button release was recorded"), ReleaseCount, 1);
	Test->TestEqual(TEXT("Injected raw mouse move was recorded"), RawMoveCount, 1);
	Test->TestEqual(TEXT("Mode 0 echoes the exact fixture count"), ParsedEventCount, 4);
	Test->TestTrue(TEXT("Recorded timestamps are monotonic"), bTimesMonotonic);

	IFileManager::Get().Delete(*EchoTest::InputFilePath());
	IFileManager::Get().Delete(*EchoTest::OutputFilePath());
	return true;
}

bool FInputReplayEchoTest::RunTest(const FString& Parameters)
{
	using namespace UE::InputReplay;

	if (!FInputReplayService::IsAvailable())
	{
		AddError(TEXT("The input replay service is unavailable."));
		return false;
	}

	// Author the source recording through the serializer so the test also
	// covers write -> parse symmetry on a real file.
	FInputReplayFileHeader Header;
	Header.BuildVersion = TEXT("EchoTest");
	Header.Platform = TEXT("Test");

	FString Content = HeaderToJsonLine(Header) + LINE_TERMINATOR;
	Content += EventToJsonLine(EchoTest::MakeAnalog(0.00, 0.5f)) + LINE_TERMINATOR;
	Content += EventToJsonLine(EchoTest::MakeButton(0.05, true)) + LINE_TERMINATOR;
	Content += EventToJsonLine(EchoTest::MakeButton(0.10, false)) + LINE_TERMINATOR;
	Content += EventToJsonLine(EchoTest::MakeRawMouseMove(0.15, 7, -3)) + LINE_TERMINATOR;

	if (!FFileHelper::SaveStringToFile(Content, *EchoTest::InputFilePath()))
	{
		AddError(TEXT("Could not write echo source file."));
		return false;
	}

	// Use mode 0 at normal speed without a loop. The test checks the exact event count.
	TSharedRef<EchoTest::FScopedPlaybackCVars> Settings = MakeShared<EchoTest::FScopedPlaybackCVars>();
	if (!Settings->SetPlayback())
	{
		AddError(TEXT("The replay settings are missing or do not accept the test values."));
		IFileManager::Get().Delete(*EchoTest::InputFilePath());
		IFileManager::Get().Delete(*EchoTest::OutputFilePath());
		return false;
	}

	FInputReplayService& Service = FInputReplayService::Get();

	const FString FileName = EchoTest::OutputFilePath();
	FString Message;
	if (!Service.StartRecording(FileName, Message))
	{
		AddError(FString::Printf(TEXT("StartRecording failed: %s"), *Message));
		Settings->Restore();
		IFileManager::Get().Delete(*EchoTest::InputFilePath());
		IFileManager::Get().Delete(*EchoTest::OutputFilePath());
		return false;
	}

	if (!Service.StartPlayback(EchoTest::InputFilePath(), Message))
	{
		AddError(FString::Printf(TEXT("StartPlayback failed: %s"), *Message));
		Service.StopRecording(Message);
		Settings->Restore();
		IFileManager::Get().Delete(*EchoTest::InputFilePath());
		IFileManager::Get().Delete(*EchoTest::OutputFilePath());
		return false;
	}

	ADD_LATENT_AUTOMATION_COMMAND(FInputReplayEchoVerifyCommand(this, Settings));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
