// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"
#include "Misc/App.h"
#include "Misc/Paths.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "PlayCheckMp4Decoder.h"
#include "PlayCheckMp4Encoder.h"
#include "PlayCheckReadbackRing.h"
#include "PlayCheckRealtimeRecorder.h"
#include "PlayCheckWindowFrameReader.h"
#include "RenderingThread.h"
#include "RHI.h"
#include "RHICommandList.h"
#include "RHIResources.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

namespace PlayCheckReadbackRingTest
{
	constexpr EAutomationTestFlags Flags = EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter;

	bool HasGpu()
	{
		return GDynamicRHI != nullptr && !GUsingNullRHI && FApp::CanEverRender();
	}

	FColor ColorOf(const int32 Index)
	{
		return FColor(static_cast<uint8>(20 * Index + 10), static_cast<uint8>(200 - 15 * Index), static_cast<uint8>(Index * 7), 255);
	}

	// Render thread: a Size texture of Format whose every byte of pixel 0..N is Fill(pixel byte), copied through Ring under Key.
	void CopyFilled_RenderThread(FRHICommandListImmediate& RHICmdList, FPlayCheckReadbackRing& Ring, const FIntPoint Size, const EPixelFormat Format,
		const TArray<uint8>& Bytes, const FString& Key)
	{
		const FTextureRHIRef Texture = RHICmdList.CreateTexture(FRHITextureCreateDesc::Create2D(TEXT("PlayCheckReadbackRingTestSource"), Size.X, Size.Y, Format)
			.SetFlags(ETextureCreateFlags::ShaderResource)
			.SetInitialState(ERHIAccess::SRVMask));
		const int32 BytesPerPixel = UE::PlayCheck::GetSurfaceBytesPerPixel(Format);
		RHICmdList.UpdateTexture2D(Texture, 0, FUpdateTextureRegion2D(0, 0, 0, 0, Size.X, Size.Y), Size.X * BytesPerPixel, Bytes.GetData());
		FPlayCheckReadbackTag Tag;
		Tag.Key = Key;
		Ring.EnqueueCopyWithTransitions_RenderThread(RHICmdList, Texture, FIntRect(FIntPoint::ZeroValue, Size), ERHIAccess::SRVMask, MoveTemp(Tag));
		Ring.Poll_RenderThread();
	}

	TArray<uint8> SolidBgra(const FIntPoint Size, const FColor Color)
	{
		TArray<uint8> Bytes;
		Bytes.SetNumUninitialized(Size.X * Size.Y * 4);
		for (int32 Pixel = 0; Pixel < Size.X * Size.Y; ++Pixel)
		{
			FMemory::Memcpy(&Bytes[Pixel * 4], &Color, 4);
		}
		return Bytes;
	}
}

// More copies than slots, of two sizes, so slots are reused and re-made: each frame comes back once, in order, under its own
// tag and with its own pixels; nothing is outstanding after the stop. Under -nullrhi every frame fails, still once each.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckReadbackRingWrapAroundTest, "PlayCheck.ReadbackRing.WrapAroundKeepsIdentity", PlayCheckReadbackRingTest::Flags)

bool FPlayCheckReadbackRingWrapAroundTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckReadbackRingTest;
	if (GDynamicRHI == nullptr)
	{
		AddInfo(TEXT("skipped: no RHI"));
		return true;
	}
	constexpr int32 Copies = 10;
	FPlayCheckReadbackRingConfig Config;
	Config.Name = TEXT("PlayCheckReadbackRingTest");
	Config.Depth = 3;
	const TSharedRef<FPlayCheckReadbackRing, ESPMode::ThreadSafe> Ring = FPlayCheckReadbackRing::Create(Config);
	TArray<FPlayCheckReadbackFrame> Frames;
	for (int32 Index = 0; Index < Copies; ++Index)
	{
		// Polled until a slot lands, as a run's ticks poll it, so no frame waits on a fence here.
		const double ReserveDeadline = FPlatformTime::Seconds() + 5.0;
		while (Ring->TryReserve() != FPlayCheckReadbackRing::EReserveResult::Reserved)
		{
			if (!TestTrue(TEXT("a slot lands within 5 s"), FPlatformTime::Seconds() < ReserveDeadline))
			{
				Ring->Stop(FPlayCheckReadbackRing::EStopMode::FailInFlight);
				return false;
			}
			Ring->Poll();
			FlushRenderingCommands();
			Ring->Harvest(Frames);
			FPlatformProcess::SleepNoStats(0.001f);
		}
		const FIntPoint Size = (Index / 2) % 2 == 0 ? FIntPoint(16, 8) : FIntPoint(8, 4);
		ENQUEUE_RENDER_COMMAND(PlayCheckReadbackRingTestCopy)(
			[Ring, Size, Bytes = SolidBgra(Size, ColorOf(Index)), Key = FString::Printf(TEXT("frame_%02d"), Index)](FRHICommandListImmediate& RHICmdList)
			{
				CopyFilled_RenderThread(RHICmdList, *Ring, Size, PF_B8G8R8A8, Bytes, Key);
			});
		Ring->Harvest(Frames);
	}
	Ring->Stop(FPlayCheckReadbackRing::EStopMode::WaitForInFlight);
	Ring->Harvest(Frames);

	TestEqual(TEXT("every copy comes back once"), Frames.Num(), Copies);
	TestEqual(TEXT("nothing is outstanding after the stop"), Ring->GetOutstandingCount(), 0);
	const FPlayCheckReadbackRingStats Stats = Ring->GetStats();
	TestTrue(TEXT("no more copies were in flight than slots"), Stats.MaxInFlight <= Config.Depth);
	for (int32 Index = 0; Index < Frames.Num(); ++Index)
	{
		const FPlayCheckReadbackFrame& Frame = Frames[Index];
		TestEqual(TEXT("frames come back in the order they were copied"), Frame.Tag.Key, FString::Printf(TEXT("frame_%02d"), Index));
		if (!HasGpu())
		{
			TestFalse(TEXT("the null RHI reads nothing, so the frame fails"), Frame.HasPixels());
			continue;
		}
		if (!TestTrue(FString::Printf(TEXT("frame %d has pixels (%s)"), Index, *Frame.Error), Frame.HasPixels()))
		{
			continue;
		}
		const FIntPoint Size = (Index / 2) % 2 == 0 ? FIntPoint(16, 8) : FIntPoint(8, 4);
		TestEqual(TEXT("its size is its own"), Frame.Size, Size);
		TestEqual(TEXT("its rows are packed tight"), Frame.SurfaceBytes.Num(), Size.X * Size.Y * 4);
		if (Frame.SurfaceBytes.Num() == Size.X * Size.Y * 4)
		{
			FColor First;
			FColor Last;
			FMemory::Memcpy(&First, Frame.SurfaceBytes.GetData(), 4);
			FMemory::Memcpy(&Last, Frame.SurfaceBytes.GetData() + Frame.SurfaceBytes.Num() - 4, 4);
			TestEqual(TEXT("its first pixel is its own colour"), First, ColorOf(Index));
			TestEqual(TEXT("its last pixel is its own colour"), Last, ColorOf(Index));
		}
		TestTrue(TEXT("sequences rise"), Index == 0 || Frame.Sequence > Frames[Index - 1].Sequence);
	}
	return true;
}

// A full ring refuses at once and counts it; a cancelled reservation frees its slot; a ring whose slots are all reserved and
// none in flight, as when a window stops presenting, refuses a waiting reservation at once without waiting, warning or
// overflowing; a stopped ring refuses everything.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckReadbackRingFullTest, "PlayCheck.ReadbackRing.FullRingRefusesAndNeverWaitsWithNothingInFlight", PlayCheckReadbackRingTest::Flags)

bool FPlayCheckReadbackRingFullTest::RunTest(const FString& Parameters)
{
	if (GDynamicRHI == nullptr)
	{
		AddInfo(TEXT("skipped: no RHI"));
		return true;
	}
	FPlayCheckReadbackRingConfig Config;
	Config.Name = TEXT("PlayCheckReadbackRingTest");
	Config.Depth = 2;
	const TSharedRef<FPlayCheckReadbackRing, ESPMode::ThreadSafe> Ring = FPlayCheckReadbackRing::Create(Config);
	TestEqual(TEXT("first slot"), Ring->TryReserve(), FPlayCheckReadbackRing::EReserveResult::Reserved);
	TestFalse(TEXT("one slot of two is not full"), Ring->IsFull());
	TestEqual(TEXT("second slot"), Ring->TryReserve(), FPlayCheckReadbackRing::EReserveResult::Reserved);
	TestTrue(TEXT("two of two is full"), Ring->IsFull());
	const double RefuseStart = FPlatformTime::Seconds();
	TestEqual(TEXT("a full ring refuses"), Ring->TryReserve(), FPlayCheckReadbackRing::EReserveResult::Full);
	// Well under the 2 s a wait would take, however loaded the machine.
	TestTrue(TEXT("without waiting"), FPlatformTime::Seconds() - RefuseStart < 0.5);
	TestEqual(TEXT("the refusal is counted"), Ring->GetStats().FullRefusals, int64(1));
	Ring->CancelReservation();
	TestEqual(TEXT("a cancelled reservation frees its slot"), Ring->TryReserve(), FPlayCheckReadbackRing::EReserveResult::Reserved);

	// Both reservations wait for copies never enqueued, as frames wait for presents a minimized window never makes.
	for (int32 Attempt = 0; Attempt < 3; ++Attempt)
	{
		double Waited = -1.0;
		const double StallStart = FPlatformTime::Seconds();
		TestEqual(TEXT("nothing in flight: refused as stalled"), Ring->ReserveOrWait(2.0, Waited), FPlayCheckReadbackRing::EReserveResult::Stalled);
		TestTrue(FString::Printf(TEXT("at once (%.1f ms)"), (FPlatformTime::Seconds() - StallStart) * 1000.0), FPlatformTime::Seconds() - StallStart < 0.5);
		TestEqual(TEXT("with no wait"), Waited, 0.0);
	}
	const FPlayCheckReadbackRingStats Stats = Ring->GetStats();
	TestEqual(TEXT("no wait is counted"), Stats.Waits, int64(0));
	TestEqual(TEXT("no overflow slot is given"), Stats.Overflows, int64(0));
	TestEqual(TEXT("each stalled refusal is counted"), Stats.StalledRefusals, int64(3));
	TestEqual(TEXT("and as a refusal"), Stats.FullRefusals, int64(4));
	TestEqual(TEXT("the reservations are still the owner's"), Ring->GetOutstandingCount(), 2);
	Ring->CancelReservation();
	Ring->CancelReservation();
	Ring->Stop(FPlayCheckReadbackRing::EStopMode::FailInFlight);
	double Waited = 0.0;
	TestEqual(TEXT("a stopped ring refuses"), Ring->TryReserve(), FPlayCheckReadbackRing::EReserveResult::Stopped);
	TestEqual(TEXT("a stopped ring refuses a waiting reservation"), Ring->ReserveOrWait(1.0, Waited), FPlayCheckReadbackRing::EReserveResult::Stopped);
	TestEqual(TEXT("nothing is outstanding"), Ring->GetOutstandingCount(), 0);
	return true;
}

// Every slot holding a copy in flight whose wait runs out: an overflow slot is given, up to twice the depth, warned of once,
// and past that the ring refuses; every copy still comes back once.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckReadbackRingOverflowTest, "PlayCheck.ReadbackRing.FullRingOverflowsPastItsWait", PlayCheckReadbackRingTest::Flags)

bool FPlayCheckReadbackRingOverflowTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckReadbackRingTest;
	if (!HasGpu())
	{
		AddInfo(TEXT("skipped: no GPU RHI, so nothing is ever in flight"));
		return true;
	}
	FPlayCheckReadbackRingConfig Config;
	Config.Name = TEXT("PlayCheckReadbackRingTest");
	Config.Depth = 2;
	const TSharedRef<FPlayCheckReadbackRing, ESPMode::ThreadSafe> Ring = FPlayCheckReadbackRing::Create(Config);
	for (int32 Index = 0; Index < Config.Depth; ++Index)
	{
		TestEqual(TEXT("a slot is free"), Ring->TryReserve(), FPlayCheckReadbackRing::EReserveResult::Reserved);
		ENQUEUE_RENDER_COMMAND(PlayCheckReadbackRingTestCopy)(
			[Ring, Bytes = SolidBgra(FIntPoint(64, 64), ColorOf(Index)), Key = FString::Printf(TEXT("frame_%02d"), Index)](FRHICommandListImmediate& RHICmdList)
			{
				CopyFilled_RenderThread(RHICmdList, *Ring, FIntPoint(64, 64), PF_B8G8R8A8, Bytes, Key);
			});
	}
	// Enqueued and not polled again, so both are in flight.
	FlushRenderingCommands();
	AddExpectedMessage(TEXT("extra staging texture"), EAutomationExpectedMessageFlags::Contains, 1);
	for (int32 Overflow = 0; Overflow < Config.Depth; ++Overflow)
	{
		double Waited = 0.0;
		TestEqual(TEXT("past the wait an overflow slot is given"), Ring->ReserveOrWait(0.0, Waited), FPlayCheckReadbackRing::EReserveResult::Reserved);
	}
	double Waited = 0.0;
	TestEqual(TEXT("at twice the depth the ring refuses"), Ring->ReserveOrWait(0.0, Waited), FPlayCheckReadbackRing::EReserveResult::Full);
	const FPlayCheckReadbackRingStats Stats = Ring->GetStats();
	TestEqual(TEXT("every overflow is counted"), Stats.Overflows, int64(2));
	TestEqual(TEXT("the refusal is counted"), Stats.FullRefusals, int64(1));
	TestEqual(TEXT("not as stalled"), Stats.StalledRefusals, int64(0));
	TestEqual(TEXT("nothing was waited for"), Stats.Waits, int64(0));
	for (int32 Reservation = 0; Reservation < Config.Depth; ++Reservation)
	{
		Ring->CancelReservation();
	}
	Ring->Stop(FPlayCheckReadbackRing::EStopMode::WaitForInFlight);
	TArray<FPlayCheckReadbackFrame> Frames;
	Ring->Harvest(Frames);
	TestEqual(TEXT("both copies come back"), Frames.Num(), Config.Depth);
	TestEqual(TEXT("nothing is outstanding"), Ring->GetOutstandingCount(), 0);
	return true;
}

// A stop the render thread reaches only after its wait ran out still hands back every copy, read or failed: the game thread
// flushes rendering rather than drop the ring with copies in it.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckReadbackRingLateStopTest, "PlayCheck.ReadbackRing.LateStopStillHandsBackEveryCopy", PlayCheckReadbackRingTest::Flags)

bool FPlayCheckReadbackRingLateStopTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckReadbackRingTest;
	if (!HasGpu())
	{
		AddInfo(TEXT("skipped: no GPU RHI, so nothing is ever in flight"));
		return true;
	}
	constexpr int32 Copies = 3;
	FPlayCheckReadbackRingConfig Config;
	Config.Name = TEXT("PlayCheckReadbackRingTest");
	Config.Depth = Copies;
	const TSharedRef<FPlayCheckReadbackRing, ESPMode::ThreadSafe> Ring = FPlayCheckReadbackRing::Create(Config);
	for (int32 Index = 0; Index < Copies; ++Index)
	{
		TestEqual(TEXT("a slot is free"), Ring->TryReserve(), FPlayCheckReadbackRing::EReserveResult::Reserved);
		ENQUEUE_RENDER_COMMAND(PlayCheckReadbackRingTestCopy)(
			[Ring, Bytes = SolidBgra(FIntPoint(64, 64), ColorOf(Index)), Key = FString::Printf(TEXT("frame_%02d"), Index)](FRHICommandListImmediate& RHICmdList)
			{
				CopyFilled_RenderThread(RHICmdList, *Ring, FIntPoint(64, 64), PF_B8G8R8A8, Bytes, Key);
			});
	}
	// Holds the render thread past the stop's whole wait.
	ENQUEUE_RENDER_COMMAND(PlayCheckReadbackRingTestBusy)([](FRHICommandListImmediate&)
		{
			FPlatformProcess::SleepNoStats(1.6f);
		});
	AddExpectedMessage(TEXT("flushing rendering so its last copies come back"), EAutomationExpectedMessageFlags::Contains, 1);
	Ring->Stop(FPlayCheckReadbackRing::EStopMode::WaitForInFlight, /*TimeoutSeconds=*/0.1);
	TArray<FPlayCheckReadbackFrame> Frames;
	Ring->Harvest(Frames);
	TestEqual(TEXT("every copy comes back"), Frames.Num(), Copies);
	TestEqual(TEXT("nothing is outstanding"), Ring->GetOutstandingCount(), 0);
	for (const FPlayCheckReadbackFrame& Frame : Frames)
	{
		TestTrue(FString::Printf(TEXT("%s is read or says why not (%s)"), *Frame.Tag.Key, *Frame.Error), Frame.HasPixels() ? !Frame.SurfaceBytes.IsEmpty() : !Frame.Error.IsEmpty());
	}
	return true;
}

// A full ring with copies in flight is waited for on the oldest copy's fence: the wait ends when that copy lands, well
// inside its timeout, takes no overflow slot, and is warned of and counted.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckReadbackRingFenceWaitTest, "PlayCheck.ReadbackRing.FullRingWaitsOnOldestFence", PlayCheckReadbackRingTest::Flags)

bool FPlayCheckReadbackRingFenceWaitTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckReadbackRingTest;
	if (!HasGpu())
	{
		AddInfo(TEXT("skipped: no GPU RHI, so nothing is ever in flight"));
		return true;
	}
	FPlayCheckReadbackRingConfig Config;
	Config.Name = TEXT("PlayCheckReadbackRingTest");
	Config.Depth = 2;
	const TSharedRef<FPlayCheckReadbackRing, ESPMode::ThreadSafe> Ring = FPlayCheckReadbackRing::Create(Config);
	for (int32 Index = 0; Index < Config.Depth; ++Index)
	{
		TestEqual(TEXT("a slot is free"), Ring->TryReserve(), FPlayCheckReadbackRing::EReserveResult::Reserved);
		ENQUEUE_RENDER_COMMAND(PlayCheckReadbackRingTestCopy)(
			[Ring, Bytes = SolidBgra(FIntPoint(512, 512), ColorOf(Index)), Key = FString::Printf(TEXT("frame_%02d"), Index)](FRHICommandListImmediate& RHICmdList)
			{
				CopyFilled_RenderThread(RHICmdList, *Ring, FIntPoint(512, 512), PF_B8G8R8A8, Bytes, Key);
			});
	}
	// The copies are enqueued, as a run's render thread has enqueued all but the last frame's when the next one is due.
	FlushRenderingCommands();
	AddExpectedMessage(TEXT("waited"), EAutomationExpectedMessageFlags::Contains, 1);
	double Waited = 0.0;
	TestEqual(TEXT("a slot is given once the oldest copy lands"), Ring->ReserveOrWait(2.0, Waited), FPlayCheckReadbackRing::EReserveResult::Reserved);
	TestTrue(FString::Printf(TEXT("the wait ended on the fence, not the timeout (%.1f ms)"), Waited * 1000.0), Waited < 1.0);
	const FPlayCheckReadbackRingStats Stats = Ring->GetStats();
	TestEqual(TEXT("the wait is counted"), Stats.Waits, int64(1));
	TestEqual(TEXT("no overflow slot was needed"), Stats.Overflows, int64(0));
	AddInfo(FString::Printf(TEXT("fence wait %.2f ms"), Waited * 1000.0));
	Ring->CancelReservation();
	Ring->Stop(FPlayCheckReadbackRing::EStopMode::WaitForInFlight);
	TArray<FPlayCheckReadbackFrame> Frames;
	Ring->Harvest(Frames);
	TestEqual(TEXT("both copies come back"), Frames.Num(), Config.Depth);
	for (const FPlayCheckReadbackFrame& Frame : Frames)
	{
		TestTrue(FString::Printf(TEXT("%s has pixels (%s)"), *Frame.Tag.Key, *Frame.Error), Frame.HasPixels() && !Frame.SurfaceBytes.IsEmpty());
	}
	return true;
}

// An abort with copies in flight fails them at once rather than wait for them; every frame still comes back, once.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckReadbackRingAbortTest, "PlayCheck.ReadbackRing.AbortFailsInFlightWithoutWaiting", PlayCheckReadbackRingTest::Flags)

bool FPlayCheckReadbackRingAbortTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckReadbackRingTest;
	if (!HasGpu())
	{
		AddInfo(TEXT("skipped: no GPU RHI, so nothing is ever in flight"));
		return true;
	}
	constexpr int32 Copies = 4;
	FPlayCheckReadbackRingConfig Config;
	Config.Name = TEXT("PlayCheckReadbackRingTest");
	Config.Depth = Copies;
	const TSharedRef<FPlayCheckReadbackRing, ESPMode::ThreadSafe> Ring = FPlayCheckReadbackRing::Create(Config);
	for (int32 Index = 0; Index < Copies; ++Index)
	{
		TestEqual(TEXT("a slot is free"), Ring->TryReserve(), FPlayCheckReadbackRing::EReserveResult::Reserved);
		ENQUEUE_RENDER_COMMAND(PlayCheckReadbackRingTestCopy)(
			[Ring, Bytes = SolidBgra(FIntPoint(256, 256), ColorOf(Index)), Key = FString::Printf(TEXT("frame_%02d"), Index)](FRHICommandListImmediate& RHICmdList)
			{
				CopyFilled_RenderThread(RHICmdList, *Ring, FIntPoint(256, 256), PF_B8G8R8A8, Bytes, Key);
			});
	}
	// Behind the copies, before anything dispatches them, so they are still in flight.
	const double StopStart = FPlatformTime::Seconds();
	Ring->Stop(FPlayCheckReadbackRing::EStopMode::FailInFlight);
	const double StopSeconds = FPlatformTime::Seconds() - StopStart;
	TArray<FPlayCheckReadbackFrame> Frames;
	Ring->Harvest(Frames);
	TestEqual(TEXT("every frame comes back"), Frames.Num(), Copies);
	TestEqual(TEXT("nothing is outstanding"), Ring->GetOutstandingCount(), 0);
	int32 Failed = 0;
	for (const FPlayCheckReadbackFrame& Frame : Frames)
	{
		Failed += Frame.HasPixels() ? 0 : 1;
		TestTrue(TEXT("a failed frame says it was still in flight"), Frame.HasPixels() || Frame.Error.Contains(TEXT("had not reached the CPU")));
	}
	// The render thread may have dispatched every copy and the GPU finished them before the stop ran; then none fails.
	AddInfo(FString::Printf(TEXT("%d of %d in flight at the abort; the stop took %.1f ms"), Failed, Copies, StopSeconds * 1000.0));
	return true;
}

// The ring's bytes per pixel follow the format: a one-byte format's rows come back one byte a pixel, as a later planar
// readback needs; formats with bigger blocks read as four.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckReadbackRingFormatTest, "PlayCheck.ReadbackRing.BytesPerPixelFollowFormat", PlayCheckReadbackRingTest::Flags)

bool FPlayCheckReadbackRingFormatTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckReadbackRingTest;
	TestEqual(TEXT("R8"), UE::PlayCheck::GetSurfaceBytesPerPixel(PF_R8), 1);
	TestEqual(TEXT("B8G8R8A8"), UE::PlayCheck::GetSurfaceBytesPerPixel(PF_B8G8R8A8), 4);
	TestEqual(TEXT("A2B10G10R10"), UE::PlayCheck::GetSurfaceBytesPerPixel(PF_A2B10G10R10), 4);
	TestEqual(TEXT("FloatRGBA"), UE::PlayCheck::GetSurfaceBytesPerPixel(PF_FloatRGBA), 8);
	TestEqual(TEXT("a block-compressed format reads as four"), UE::PlayCheck::GetSurfaceBytesPerPixel(PF_DXT1), 4);
	// A frame in a format with no conversion is listed missing rather than written as a black or garbled PNG.
	TestTrue(TEXT("B8G8R8A8 is converted"), UE::PlayCheck::IsConvertedSurfaceFormat(PF_B8G8R8A8));
	TestTrue(TEXT("A2B10G10R10 is converted"), UE::PlayCheck::IsConvertedSurfaceFormat(PF_A2B10G10R10));
	TestFalse(TEXT("R8 is not"), UE::PlayCheck::IsConvertedSurfaceFormat(PF_R8));
	TestFalse(TEXT("FloatR11G11B10, four bytes but not BGRA, is not"), UE::PlayCheck::IsConvertedSurfaceFormat(PF_FloatR11G11B10));
	TArray<FColor> Converted;
	const uint8 OneByte[4] = { 1, 2, 3, 4 };
	UE::PlayCheck::ConvertSurfaceToBGRA(OneByte, 4, 4, 1, PF_R8, Converted);
	TestTrue(TEXT("a format with no conversion and another pixel size is black, never read past its rows"),
		Converted.Num() == 4 && Converted[0] == FColor(0, 0, 0, 0) && Converted[3] == FColor(0, 0, 0, 0));
	if (!HasGpu())
	{
		AddInfo(TEXT("no GPU RHI: the R8 copy is not made"));
		return true;
	}
	const FIntPoint Size(16, 6);
	TArray<uint8> Bytes;
	Bytes.SetNumUninitialized(Size.X * Size.Y);
	for (int32 Pixel = 0; Pixel < Bytes.Num(); ++Pixel)
	{
		Bytes[Pixel] = static_cast<uint8>(Pixel * 3 + 1);
	}
	FPlayCheckReadbackRingConfig Config;
	Config.Name = TEXT("PlayCheckReadbackRingTest");
	Config.Depth = 2;
	const TSharedRef<FPlayCheckReadbackRing, ESPMode::ThreadSafe> Ring = FPlayCheckReadbackRing::Create(Config);
	TestEqual(TEXT("a slot is free"), Ring->TryReserve(), FPlayCheckReadbackRing::EReserveResult::Reserved);
	ENQUEUE_RENDER_COMMAND(PlayCheckReadbackRingTestCopyR8)(
		[Ring, Size, Bytes](FRHICommandListImmediate& RHICmdList)
		{
			CopyFilled_RenderThread(RHICmdList, *Ring, Size, PF_R8, Bytes, TEXT("r8"));
		});
	Ring->Stop(FPlayCheckReadbackRing::EStopMode::WaitForInFlight);
	TArray<FPlayCheckReadbackFrame> Frames;
	Ring->Harvest(Frames);
	if (!TestEqual(TEXT("one frame"), Frames.Num(), 1) || !TestTrue(FString::Printf(TEXT("it has pixels (%s)"), *Frames[0].Error), Frames[0].HasPixels()))
	{
		return false;
	}
	TestEqual(TEXT("one byte a pixel, packed tight"), Frames[0].SurfaceBytes.Num(), Bytes.Num());
	TestTrue(TEXT("the bytes are the texture's"), Frames[0].SurfaceBytes == Bytes);
	return true;
}

// A recording falls back to software only when no hardware encoder exists, or when forced; a refused session does not.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckSoftwareFallbackSelectionTest, "PlayCheck.RealtimeRecorder.SoftwareFallbackSelection", PlayCheckReadbackRingTest::Flags)

bool FPlayCheckSoftwareFallbackSelectionTest::RunTest(const FString& Parameters)
{
	TestTrue(TEXT("no hardware encoder"), FPlayCheckRealtimeRecorder::ShouldEncodeInSoftware(/*bForced=*/false, /*bNoHardwareBackend=*/true));
	TestFalse(TEXT("a hardware encoder that refused its session"), FPlayCheckRealtimeRecorder::ShouldEncodeInSoftware(/*bForced=*/false, /*bNoHardwareBackend=*/false));
	TestTrue(TEXT("forced"), FPlayCheckRealtimeRecorder::ShouldEncodeInSoftware(/*bForced=*/true, /*bNoHardwareBackend=*/false));
	return true;
}

namespace PlayCheckReadbackRingTest
{
	FString SinkTestPath(const TCHAR* const Name)
	{
		return FPaths::ConvertRelativePathToFull(FPaths::AutomationTransientDir() / Name);
	}


	// Saturated colours far apart, which a wrong YUV matrix moves by tens of levels, with alpha 0 as a backbuffer's may be.
	FColor CycleColor(const int32 Index)
	{
		static const FColor Colors[] = { FColor(50, 200, 50, 0), FColor(200, 40, 60, 0), FColor(40, 60, 210, 0), FColor(220, 220, 40, 0) };
		return Colors[Index % UE_ARRAY_COUNT(Colors)];
	}

	bool IsNear(const FColor A, const FColor B, const int32 Tolerance)
	{
		return FMath::Abs(A.R - B.R) <= Tolerance && FMath::Abs(A.G - B.G) <= Tolerance && FMath::Abs(A.B - B.B) <= Tolerance;
	}
}

// Saturated colours come back through PlayCheck's own decoder as they went in, at a size below 720 lines, one above, and
// one the encoder pads: the frames are converted with BT.709, which the container says.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPlayCheckMp4ColourTest, "PlayCheck.Mp4Encoder.ColoursRoundTripAtEverySize", PlayCheckReadbackRingTest::Flags)

bool FPlayCheckMp4ColourTest::RunTest(const FString& Parameters)
{
	using namespace PlayCheckReadbackRingTest;
	if (!IsPlayCheckMediaFoundationAvailable())
	{
		AddInfo(TEXT("skipped: Media Foundation is not installed"));
		return true;
	}
	constexpr int32 ColourCount = 4;
	for (const FIntPoint Size : { FIntPoint(320, 180), FIntPoint(1280, 720), FIntPoint(65, 37) })
	{
		const FString Mp4Path = SinkTestPath(*FString::Printf(TEXT("PlayCheckMp4Colour%dx%d.mp4"), Size.X, Size.Y));
		IFileManager::Get().Delete(*Mp4Path, false, true, true);
		FPlayCheckMp4Encoder Encoder;
		if (!TestTrue(FString::Printf(TEXT("%dx%d opens (%s)"), Size.X, Size.Y, *Encoder.GetLastError()), Encoder.Initialize(Mp4Path, Size.X, Size.Y, 30, 30)))
		{
			Encoder.Abandon();
			return false;
		}
		// Three frames of each, so the lossy encode settles on the last.
		for (int32 Frame = 0; Frame < ColourCount * 3; ++Frame)
		{
			TArray<FColor> Pixels;
			Pixels.Init(CycleColor(Frame / 3), Size.X * Size.Y);
			TestTrue(TEXT("the frame is written"), Encoder.WriteFrame(Pixels, Size.X, Size.Y));
		}
		TestTrue(FString::Printf(TEXT("%dx%d finalizes (%s)"), Size.X, Size.Y, *Encoder.GetLastError()), Encoder.Finalize());
		FPlayCheckMp4Decoder Decoder;
		FString Error;
		if (!TestTrue(FString::Printf(TEXT("%dx%d opens to decode (%s)"), Size.X, Size.Y, *Error), Decoder.Open(Mp4Path, Error)))
		{
			return false;
		}
		int32 FramesDecoded = 0;
		for (int32 Frame = 0; ; ++Frame)
		{
			TArray<FColor> Pixels;
			double Seconds = 0.0;
			bool bEnd = false;
			if (!Decoder.ReadNextFrame(Pixels, Seconds, bEnd, Error) || bEnd)
			{
				break;
			}
			++FramesDecoded;
			const int32 Centre = Decoder.GetWidth() * (Decoder.GetHeight() / 2) + Decoder.GetWidth() / 2;
			if (Frame % 3 == 2 && Pixels.IsValidIndex(Centre))
			{
				TestTrue(FString::Printf(TEXT("%dx%d frame %d decodes as %s, near %s"), Size.X, Size.Y, Frame, *Pixels[Centre].ToString(),
					*CycleColor(Frame / 3).ToString()), IsNear(Pixels[Centre], CycleColor(Frame / 3), 6));
			}
		}
		TestEqual(FString::Printf(TEXT("%dx%d decodes every frame (%s)"), Size.X, Size.Y, *Error), FramesDecoded, ColourCount * 3);
		Decoder.Close();
		IFileManager::Get().Delete(*Mp4Path, false, true, true);
	}
	// What the conversion costs a frame, on the task workers it spreads over.
	for (const FIntPoint Size : { FIntPoint(1280, 720), FIntPoint(1920, 1080) })
	{
		TArray<FColor> Pixels;
		Pixels.Init(CycleColor(1), Size.X * Size.Y);
		TArray<uint8> I420;
		I420.SetNumUninitialized(Size.X * Size.Y * 3 / 2);
		constexpr int32 Repeats = 50;
		const double Start = FPlatformTime::Seconds();
		for (int32 Repeat = 0; Repeat < Repeats; ++Repeat)
		{
			UE::PlayCheck::ConvertBgraToI420(Pixels.GetData(), Size.X, Size.X, Size.Y, Size.X, Size.Y, I420.GetData());
		}
		AddInfo(FString::Printf(TEXT("BGRA to I420 at %dx%d: %.2f ms a frame"), Size.X, Size.Y, (FPlatformTime::Seconds() - Start) * 1000.0 / Repeats));
	}
	return true;
}

#endif
