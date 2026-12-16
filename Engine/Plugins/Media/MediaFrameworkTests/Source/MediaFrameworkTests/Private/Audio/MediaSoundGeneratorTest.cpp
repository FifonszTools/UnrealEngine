// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "IMediaAudioSample.h"
#include "IMediaTimeSource.h"
#include "IMediaTracks.h"
#include "MediaPlayer.h"
#include "MediaPlayerFacade.h"
#include "MediaPlayerTestFakes.h"
#include "MediaSamples.h"
#include "MediaSoundComponent.h"
#include "Misc/DefinePrivateMemberPtr.h"
#include "Misc/Timespan.h"
#include "Sound/SoundGenerator.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

// The audio mixer reaches the generator of a synth component through the component's synth sound, which exists only with an
// audio device. The tests call the component's protected factory function directly instead.
UE_DEFINE_PRIVATE_MEMBER_PTR(ISoundGeneratorPtr(const FSoundGeneratorInitParams&), GMediaSoundComponentCreateSoundGenerator, UMediaSoundComponent, CreateSoundGenerator);

namespace UE::MediaFrameworkTests::SoundGenerator
{
	using namespace UE::MediaTestSupport;

	constexpr int32 OutputSampleRate = 48000;
	constexpr int32 FramesPerCallback = 1024;

	/** Interleaved PCM as a player plug-in delivers it. */
	class FFakeAudioSample : public IMediaAudioSample
	{
	public:

		FFakeAudioSample(EMediaAudioSampleFormat InFormat, uint32 InChannels, uint32 InFrames, TArray<uint8>&& InBuffer)
			: Buffer(MoveTemp(InBuffer))
			, Format(InFormat)
			, Channels(InChannels)
			, Frames(InFrames)
		{
		}

		virtual const void* GetBuffer() override
		{
			return Buffer.GetData();
		}

		virtual uint32 GetChannels() const override
		{
			return Channels;
		}

		virtual FTimespan GetDuration() const override
		{
			return FTimespan::FromSeconds(static_cast<double>(Frames) / OutputSampleRate);
		}

		virtual EMediaAudioSampleFormat GetFormat() const override
		{
			return Format;
		}

		virtual uint32 GetFrames() const override
		{
			return Frames;
		}

		virtual uint32 GetSampleRate() const override
		{
			return OutputSampleRate;
		}

		virtual FMediaTimeStamp GetTime() const override
		{
			return FMediaTimeStamp(FTimespan::Zero(), 0, 0);
		}

	private:

		TArray<uint8> Buffer;
		EMediaAudioSampleFormat Format;
		uint32 Channels;
		uint32 Frames;
	};

	TSharedRef<FFakeAudioSample, ESPMode::ThreadSafe> MakeFloatSample(uint32 InChannels, uint32 InFrames, TFunctionRef<float(uint32, uint32)> InValue)
	{
		TArray<uint8> Buffer;
		Buffer.SetNumZeroed(InChannels * InFrames * sizeof(float));
		float* Samples = reinterpret_cast<float*>(Buffer.GetData());
		for (uint32 Frame = 0; Frame < InFrames; ++Frame)
		{
			for (uint32 Channel = 0; Channel < InChannels; ++Channel)
			{
				Samples[Frame * InChannels + Channel] = InValue(Frame, Channel);
			}
		}
		return MakeShared<FFakeAudioSample, ESPMode::ThreadSafe>(EMediaAudioSampleFormat::Float, InChannels, InFrames, MoveTemp(Buffer));
	}

	int32 CountNonSilent(TConstArrayView<float> InSamples)
	{
		int32 NumNonSilent = 0;
		for (const float Value : InSamples)
		{
			if (Value != 0.0f)
			{
				++NumNonSilent;
			}
		}
		return NumNonSilent;
	}

	/**
	 * A media sound component bound to a playing media player of the rig, and the sound generator the component hands the
	 * audio mixer. The test creates the generator with the component's own factory function and pulls the PCM a mixer
	 * callback would pull, so no audio device is needed.
	 */
	class FSoundComponentRig
	{
	public:

		FSoundComponentRig(FAutomationTestBase& InTest, FPlayerTestRig& InRig)
			: Test(InTest)
			, Rig(InRig)
		{
		}

		~FSoundComponentRig()
		{
			Generator.Reset();
			if (SoundComponent.IsValid())
			{
				SoundComponent->RemoveClockSink();
				SoundComponent->SetActiveFlag(false);
			}
		}

		FSoundComponentRig(const FSoundComponentRig&) = delete;
		FSoundComponentRig& operator=(const FSoundComponentRig&) = delete;

		/** Opens and plays media with one audio track, then attaches the sound component. False when a step failed (reported). */
		bool Start(FName InPlayerName, const FString& InUrlScheme, int32 InNumOutputChannels)
		{
			NumOutputChannels = InNumOutputChannels;
			FFakePlayerFactory& Factory = Rig.AddFactory(InPlayerName, InUrlScheme);
			Factory.PlayerConfig.bHasAudioTrack = true;
			MediaPlayer = Rig.CreateMediaPlayer();
			if (!Test.TestTrue(TEXT("The open starts"), MediaPlayer->OpenSource(Rig.MakeSource(InUrlScheme + TEXT("clip")))))
			{
				return false;
			}
			Rig.Tick(2);
			FakePlayer = Factory.LastPlayer;
			if (!Test.TestTrue(TEXT("The media is open and playing"), FakePlayer.IsValid() && MediaPlayer->IsPlaying()))
			{
				return false;
			}

			SoundComponent.Reset(NewObject<UMediaSoundComponent>(GetTransientPackage()));
			SoundComponent->SetMediaPlayer(MediaPlayer);
			// The component attaches its sample queue only while it is active. Activate() cannot start the synth without an
			// audio device, so the test sets the active flag directly.
			SoundComponent->SetActiveFlag(true);
			SoundComponent->AddClockSink();
			Rig.Tick(2);
			{
				const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> PinnedPlayer = FakePlayer.Pin();
				if (!Test.TestTrue(TEXT("The sound component attached its audio sink, so the player has its audio track selected"),
					PinnedPlayer.IsValid() && (PinnedPlayer->GetSelectedTrack(EMediaTrackType::Audio) == 0)))
				{
					return false;
				}
			}

			FSoundGeneratorInitParams InitParams;
			InitParams.SampleRate = static_cast<float>(OutputSampleRate);
			InitParams.NumChannels = NumOutputChannels;
			InitParams.NumFramesPerCallback = FramesPerCallback;
			InitParams.AudioMixerNumOutputFrames = FramesPerCallback;
			Generator = (SoundComponent.Get()->*GMediaSoundComponentCreateSoundGenerator)(InitParams);
			return Test.TestTrue(TEXT("The sound component creates a sound generator for the mixer"), Generator.IsValid());
		}

		/** The player delivers an audio sample; the facade passes it to the audio sink as the media ticker thread does. */
		void QueueAudio(const TSharedRef<FFakeAudioSample, ESPMode::ThreadSafe>& InSample)
		{
			if (const TSharedPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> PinnedPlayer = FakePlayer.Pin())
			{
				PinnedPlayer->GetFakeSamples().AddAudio(InSample);
			}
			MediaPlayer->GetPlayerFacade()->TickTickable();
		}

		/** One mixer callback of InNumFrames interleaved frames. The buffer starts as garbage, as a mixer buffer may. */
		TArray<float> Generate(int32 InNumFrames)
		{
			TArray<float> Output;
			Output.Init(-7.0f, InNumFrames * NumOutputChannels);
			Generator->OnGenerateAudio(Output.GetData(), Output.Num());
			return Output;
		}

		/** The media time of the audio the generator played last, which the component reports to the player for A/V sync. */
		FTimespan GetLastPlayTime() const
		{
			// The component creates an FMediaSoundGenerator and casts it back the same way.
			return static_cast<const FMediaSoundGenerator*>(Generator.Get())->GetLastPlayTime();
		}

		UMediaPlayer* GetMediaPlayer() const
		{
			return MediaPlayer;
		}

	private:

		FAutomationTestBase& Test;
		FPlayerTestRig& Rig;
		UMediaPlayer* MediaPlayer = nullptr;
		TWeakPtr<FFakeMediaPlayer, ESPMode::ThreadSafe> FakePlayer;
		TStrongObjectPtr<UMediaSoundComponent> SoundComponent;
		ISoundGeneratorPtr Generator;
		int32 NumOutputChannels = 2;
	};
}


/** PCM from a media player's audio samples to what UMediaSoundComponent hands the audio mixer. Needs no audio device. */
BEGIN_DEFINE_SPEC(FMediaSoundGeneratorSpec, "Media.Audio.Contract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FMediaSoundGeneratorSpec)

void FMediaSoundGeneratorSpec::Define()
{
	using namespace UE::MediaTestSupport;
	using namespace UE::MediaFrameworkTests::SoundGenerator;

	Describe(TEXT("Generator"), [this]()
	{
		It(TEXT("UnderrunPlaysWhatIsQueuedThenSilence"), [this]()
		{
			FPlayerTestRig Rig(*this);
			if (!Rig.IsReady())
			{
				return;
			}
			FSoundComponentRig Sound(*this, Rig);
			if (!Sound.Start(FName("MpcSoundUnderrunPlayer"), TEXT("mpcsoundunderrun://"), /*InNumOutputChannels*/ 2))
			{
				return;
			}

			constexpr int32 QueuedFrames = 256;
			constexpr int32 RequestedFrames = 1024;
			Sound.QueueAudio(MakeFloatSample(2, QueuedFrames, [](uint32 InFrame, uint32 InChannel) { return (InChannel == 0) ? 0.25f : -0.25f; }));
			const TArray<float> Output = Sound.Generate(RequestedFrames);

			int32 FramesPlayed = 0;
			while ((FramesPlayed < RequestedFrames) && (Output[FramesPlayed * 2] == 0.25f) && (Output[FramesPlayed * 2 + 1] == -0.25f))
			{
				++FramesPlayed;
			}
			// The resampler keeps the last queued frame back to interpolate towards the next sample.
			TestTrue(FString::Printf(TEXT("The queued audio plays unchanged on both channels (%d of %d frames)"), FramesPlayed, QueuedFrames),
				(FramesPlayed >= QueuedFrames - 1) && (FramesPlayed <= QueuedFrames));
			TestEqual(TEXT("Once the queue runs dry the rest of the buffer is silence, not stale data"),
				CountNonSilent(TConstArrayView<float>(Output).RightChop(FramesPlayed * 2)), 0);
			TestTrue(TEXT("The time of the audio played is reported for A/V sync"), Sound.GetLastPlayTime() >= FTimespan::Zero());
		});

		It(TEXT("PausedPlaybackIsSilentAndReportsNoPlayTime"), [this]()
		{
			FPlayerTestRig Rig(*this);
			if (!Rig.IsReady())
			{
				return;
			}
			FSoundComponentRig Sound(*this, Rig);
			if (!Sound.Start(FName("MpcSoundPausedPlayer"), TEXT("mpcsoundpaused://"), /*InNumOutputChannels*/ 2))
			{
				return;
			}

			constexpr int32 QueuedFrames = 256;
			Sound.QueueAudio(MakeFloatSample(2, QueuedFrames, [](uint32 InFrame, uint32 InChannel) { return 0.5f; }));
			UMediaPlayer* MediaPlayer = Sound.GetMediaPlayer();
			TestTrue(TEXT("Pause succeeds"), MediaPlayer->Pause());
			Rig.Tick();

			const TArray<float> Paused = Sound.Generate(QueuedFrames);
			TestEqual(TEXT("A paused player outputs silence"), CountNonSilent(Paused), 0);
			TestEqual(TEXT("A paused player reports no play time, so the audio clock does not move"), Sound.GetLastPlayTime(), FTimespan::MinValue());

			TestTrue(TEXT("Play succeeds"), MediaPlayer->Play());
			Rig.Tick();
			const TArray<float> Resumed = Sound.Generate(QueuedFrames);
			int32 FramesPlayed = 0;
			while ((FramesPlayed < QueuedFrames) && (Resumed[FramesPlayed * 2] == 0.5f) && (Resumed[FramesPlayed * 2 + 1] == 0.5f))
			{
				++FramesPlayed;
			}
			TestTrue(FString::Printf(TEXT("Pausing does not consume the queued audio: resumed playback plays all of it (%d of %d frames)"), FramesPlayed, QueuedFrames),
				FramesPlayed >= QueuedFrames - 1);
		});

		It(TEXT("MonoSourcePlaysOnBothStereoChannels"), [this]()
		{
			FPlayerTestRig Rig(*this);
			if (!Rig.IsReady())
			{
				return;
			}
			FSoundComponentRig Sound(*this, Rig);
			if (!Sound.Start(FName("MpcSoundMonoPlayer"), TEXT("mpcsoundmono://"), /*InNumOutputChannels*/ 2))
			{
				return;
			}

			Sound.QueueAudio(MakeFloatSample(1, 256, [](uint32 InFrame, uint32 InChannel) { return 0.8f; }));
			const TArray<float> Output = Sound.Generate(128);
			TestTrue(FString::Printf(TEXT("A mono source is heard on the left channel (%.3f)"), Output[0]), Output[0] > 0.4f);
			TestEqual(TEXT("A mono source is heard equally on the right channel"), Output[1], Output[0]);
		});
	});
}


/** What the media sound path relies on from the audio libraries. */
BEGIN_DEFINE_SPEC(FMediaAudioAssumptionSpec, "Media.Audio.Assumption", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FMediaAudioAssumptionSpec)

void FMediaAudioAssumptionSpec::Define()
{
	using namespace UE::MediaTestSupport;
	using namespace UE::MediaFrameworkTests::SoundGenerator;

	Describe(TEXT("SignalProcessing"), [this]()
	{
		It(TEXT("Pcm16IsConvertedToUnitRangeFloat"), [this]()
		{
			FPlayerTestRig Rig(*this);
			if (!Rig.IsReady())
			{
				return;
			}
			FSoundComponentRig Sound(*this, Rig);
			if (!Sound.Start(FName("MpcSoundPcm16Player"), TEXT("mpcsoundpcm16://"), /*InNumOutputChannels*/ 1))
			{
				return;
			}

			// Decoders deliver 16-bit PCM; the media resampler converts it with Audio::ArrayPcm16ToFloat from SignalProcessing.
			const TArray<int16> Pcm = { 16384, -32768, 8192, 0, -16384, 32767, 4096, -8192 };
			TArray<uint8> Buffer;
			Buffer.Append(reinterpret_cast<const uint8*>(Pcm.GetData()), Pcm.Num() * sizeof(int16));
			Sound.QueueAudio(MakeShared<FFakeAudioSample, ESPMode::ThreadSafe>(EMediaAudioSampleFormat::Int16, 1, Pcm.Num(), MoveTemp(Buffer)));
			const TArray<float> Output = Sound.Generate(Pcm.Num());

			// The resampler keeps the last frame back, so the last value is not compared.
			for (int32 Index = 0; Index < Pcm.Num() - 1; ++Index)
			{
				TestNearlyEqual(*FString::Printf(TEXT("Sample %d (%d) is %d / 32768"), Index, Pcm[Index], Pcm[Index]), Output[Index], Pcm[Index] / 32768.0f, 1.0e-4f);
			}
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
