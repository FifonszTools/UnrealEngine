// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_SERVER

#include "IElectraAudioSample.h"
#include "IElectraTextureSample.h"
#include "IMediaTimeSource.h"
#include "MediaObjectPool.h"
#include "Misc/Timespan.h"
#include "Templates/SharedPointer.h"

namespace UE::ElectraSamplePoolTests
{
	/** Minimal texture sample on top of the shared Electra base class; it holds no pixels. */
	class FPoolTestTextureSample : public IElectraTextureSampleBase
	{
	public:
		virtual const void* GetBuffer() override { return nullptr; }
		virtual uint32 GetStride() const override { return 0; }
		virtual EMediaTextureSampleFormat GetFormat() const override { return EMediaTextureSampleFormat::Undefined; }
#if WITH_ENGINE
		virtual FRHITexture* GetTexture() const override { return nullptr; }
#endif
	};

	/** Stands in for the decoder output handler that wants each sample back when the renderer is done with it. */
	struct FReleaseRecorder
	{
		int32 NumAudioReleases = 0;
		int32 NumTextureReleases = 0;
		uint64 LastUseId = 0;

		void OnAudioReleased(FElectraAudioSample* InSample, uint64 InUseId)
		{
			++NumAudioReleases;
			LastUseId = InUseId;
		}

		void OnTextureReleased(IElectraTextureSampleBase* InSample, uint64 InUseId)
		{
			++NumTextureReleases;
			LastUseId = InUseId;
		}
	};
}

using namespace UE::ElectraSamplePoolTests;

constexpr EAutomationTestFlags ElectraSamplePoolTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSamplesAudioAllocateTest, "Media.Samples.Contract.ElectraAudio.AllocateGrowsOnly", ElectraSamplePoolTestFlags)
bool FElectraSamplesAudioAllocateTest::RunTest(const FString& Parameters)
{
	FElectraAudioSample Sample;
	TestTrue(TEXT("Allocate 2 channels x 100 frames"), Sample.AllocateFor(EMediaAudioSampleFormat::Float, 2, 100));
	TestEqual(TEXT("Allocated bytes = 4 * 2 * 100"), Sample.GetAllocatedSize(), 800u);
	TestEqual(TEXT("Frames stored"), Sample.GetFrames(), 100u);
	TestEqual(TEXT("Channels stored"), Sample.GetChannels(), 2u);
	TestNotNull(TEXT("Buffer exists"), Sample.GetBuffer());
	const void* FirstBuffer = Sample.GetBuffer();

	TestTrue(TEXT("Smaller request"), Sample.AllocateFor(EMediaAudioSampleFormat::Float, 1, 10));
	TestEqual(TEXT("A smaller request keeps the larger buffer"), Sample.GetAllocatedSize(), 800u);
	TestTrue(TEXT("A smaller request does not move the buffer"), Sample.GetBuffer() == FirstBuffer);
	TestEqual(TEXT("Frames follow the last request"), Sample.GetFrames(), 10u);
	TestEqual(TEXT("Channels follow the last request"), Sample.GetChannels(), 1u);

	TestTrue(TEXT("Larger request"), Sample.AllocateFor(EMediaAudioSampleFormat::Float, 8, 1024));
	TestEqual(TEXT("A larger request grows the buffer"), Sample.GetAllocatedSize(), 32768u);

	TestTrue(TEXT("Zero frames"), Sample.AllocateFor(EMediaAudioSampleFormat::Float, 2, 0));
	TestEqual(TEXT("Zero frames stored"), Sample.GetFrames(), 0u);

	const FMediaTimeStamp Time(FTimespan::FromSeconds(3.0), 2, 1);
	Sample.SetParameters(48000, Time, FTimespan::FromMilliseconds(20.0));
	TestEqual(TEXT("Sample rate"), Sample.GetSampleRate(), 48000u);
	TestTrue(TEXT("Time with sequence and loop index"), Sample.GetTime() == Time);
	TestEqual(TEXT("Duration"), Sample.GetDuration(), FTimespan::FromMilliseconds(20.0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSamplesAudioPoolReleaseTest, "Media.Samples.Contract.ElectraAudio.PoolReleaseNotifiesEachUse", ElectraSamplePoolTestFlags)
bool FElectraSamplesAudioPoolReleaseTest::RunTest(const FString& Parameters)
{
	FReleaseRecorder Recorder;
	FElectraAudioSamplePool Pool;
	FElectraAudioSample* FirstRaw = nullptr;
	{
		TSharedRef<FElectraAudioSample, ESPMode::ThreadSafe> Sample = Pool.AcquireShared();
		FirstRaw = &Sample.Get();
		Sample->GetReleaseDelegate().BindRaw(&Recorder, &FReleaseRecorder::OnAudioReleased, (uint64)1);
	}
	TestEqual(TEXT("Releasing the sample notifies the owner"), Recorder.NumAudioReleases, 1);
	TestEqual(TEXT("Released sample is pooled"), Pool.Num(), 1);
	{
		TSharedRef<FElectraAudioSample, ESPMode::ThreadSafe> Sample = Pool.AcquireShared();
		TestTrue(TEXT("The pooled sample is reused"), &Sample.Get() == FirstRaw);
		TestFalse(TEXT("A reused sample has no stale release delegate"), Sample->GetReleaseDelegate().IsBound());
		Sample->GetReleaseDelegate().BindRaw(&Recorder, &FReleaseRecorder::OnAudioReleased, (uint64)2);
	}
	TestEqual(TEXT("The second use notifies again"), Recorder.NumAudioReleases, 2);
	TestEqual(TEXT("The notification belongs to the second use"), Recorder.LastUseId, (uint64)2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSamplesTextureReleaseTest, "Media.Samples.Contract.ElectraTexture.ReleaseNotifiesEachUse", ElectraSamplePoolTestFlags)
bool FElectraSamplesTextureReleaseTest::RunTest(const FString& Parameters)
{
	// The pool drives a sample through InitializePoolable (taken from the pool) and ShutdownPoolable (given back).
	// The video output handler binds the release delegate for each use and counts on it to free its slot.
	FReleaseRecorder Recorder;
	{
		FPoolTestTextureSample Sample;

		Sample.InitializePoolable();
		Sample.GetReleaseDelegate().BindRaw(&Recorder, &FReleaseRecorder::OnTextureReleased, (uint64)1);
		Sample.ShutdownPoolable();
		TestEqual(TEXT("First use: release notifies the owner"), Recorder.NumTextureReleases, 1);
		TestFalse(TEXT("First use: delegate is unbound after release"), Sample.GetReleaseDelegate().IsBound());

		Sample.ShutdownPoolable();
		TestEqual(TEXT("A second shutdown of the same use does not notify twice"), Recorder.NumTextureReleases, 1);

		Sample.InitializePoolable();
		Sample.GetReleaseDelegate().BindRaw(&Recorder, &FReleaseRecorder::OnTextureReleased, (uint64)2);
		Sample.ShutdownPoolable();
		TestEqual(TEXT("Second use: release notifies the owner again"), Recorder.NumTextureReleases, 2);
		TestEqual(TEXT("Second use: notification carries the second use id"), Recorder.LastUseId, (uint64)2);
		TestFalse(TEXT("Second use: delegate is unbound after release"), Sample.GetReleaseDelegate().IsBound());
		// Make sure the destructor cannot call into the recorder whatever the outcome above.
		Sample.GetReleaseDelegate().Unbind();
	}
	TestEqual(TEXT("Destroying a released sample does not notify again"), Recorder.NumTextureReleases, 2);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && !UE_SERVER
