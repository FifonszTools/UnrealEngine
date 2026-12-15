// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "PlayCheckRealtimeRecorder.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/FileManager.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckRealtimeKeyframeCadenceTest,
	"PlayCheck.RealtimeRecorder.KeyframeCadence", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI)

bool FPlayCheckRealtimeKeyframeCadenceTest::RunTest(const FString& Parameters)
{
	const FString Directory = FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir());
	const FString Tag = TEXT("PlayCheckVP9Keyframes_") + FGuid::NewGuid().ToString(EGuidFormats::Digits);
	ON_SCOPE_EXIT
	{
		const FString Path = Directory / (Tag + TEXT(".mp4"));
		IFileManager::Get().Delete(*Path);
		IFileManager::Get().Delete(*(Path + TEXT(".partial")));
	};

	// Exercise the actual muxer and encoder above the recorder's nominal frame-rate limit.
	const FIntPoint Size(160, 90);
	TArray<FColor> Pixels;
	Pixels.Init(FColor::Green, Size.X * Size.Y);
	FPlayCheckRealtimeRecordOptions Options;
	Options.RecordFps = 144;
	FPlayCheckRealtimeRecorder Recorder;
	UTEST_EQUAL("no codec before a session opens", Recorder.GetCodecLabel(), FString(TEXT("none")));
	Recorder.StartPacedForTest(Directory, Tag, Options);
	constexpr int32 Count = 320;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		FPlayCheckPacedFrame Frame;
		Frame.EngineFrame = Index;
		Frame.Key = FString::FromInt(Index);
		Frame.TimeHns = FPlayCheckRealtimeRecorder::GetFrameTimeHns(Index, Options.RecordFps);
		Recorder.FilmCpuFrameForTest(MoveTemp(Frame), Size, Pixels);
	}
	Recorder.Stop();
	UTEST_EQUAL("recording finalized", Recorder.GetMp4Status(), FString(TEXT("ok")));
	UTEST_EQUAL("VP9 selected", Recorder.GetCodecLabel(), FString(TEXT("vp9")));
	UTEST_EQUAL("actual backend for diagnostics", FString(Recorder.GetEncoderBackend()), FString(TEXT("libvpx")));
	const TArray<FPlayCheckMuxedFrame>& Frames = Recorder.GetMuxedFrames();
	UTEST_EQUAL("all paced frames retained", Frames.Num(), Count);
	UTEST_TRUE("first sample is a keyframe", Frames[0].bKeyframe);
	int32 LastKey = 0;
	for (int32 Index = 0; Index < Count; ++Index)
	{
		UTEST_EQUAL("frame identity", Frames[Index].EngineFrame, static_cast<int64>(Index));
		UTEST_EQUAL("sample time", Frames[Index].TimeHns, (static_cast<int64>(Index) * 10000000 + 72) / 144);
		UTEST_TRUE("keyframe gap within one frame of a second", Index - LastKey <= 145);
		if (Frames[Index].bKeyframe)
		{
			UTEST_TRUE("static frames do not force early keyframes", Index == 0 || Index - LastKey >= 143);
			LastKey = Index;
		}
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
