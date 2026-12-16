// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SubsonicGenerator.h"

#include "DSP/Dsp.h"
#include "DSP/FloatArrayMath.h"
#include "IAudioMixerGeneratorSource.h"
#include "Math/NumericLimits.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "StandardDataStores/SubsonicWaveGenerator.h"
#include "StructUtils/PropertyBag.h"
#include "SubsonicBuiltInParameters.h"
#include "SubsonicCoreLog.h"
#include "SubsonicMemory.h"
#include "SubsonicParameterStore.h"

namespace UE::Subsonic
{
	namespace GeneratorPrivate
	{
		bool TryGetBagFloat(const FInstancedPropertyBag& InBag, const FPropertyBagPropertyDesc& Desc, float& OutValue)
		{
			if (Desc.ValueType == EPropertyBagPropertyType::Float)
			{
				TValueOrError<float, EPropertyBagResult> Result = InBag.GetValueFloat(Desc);
				if (Result.HasValue())
				{
					OutValue = Result.GetValue();
					return true;
				}
			}
			else if (Desc.ValueType == EPropertyBagPropertyType::Double)
			{
				TValueOrError<double, EPropertyBagResult> Result = InBag.GetValueDouble(Desc);
				if (Result.HasValue())
				{
					OutValue = static_cast<float>(Result.GetValue());
					return true;
				}
			}
			return false;
		}
	} // namespace GeneratorPrivate

	const TMap<FName, FSubsonicGenerator::FBuiltInParamHandler>& FSubsonicGenerator::GetBuiltInParams()
	{
		static const TMap<FName, FBuiltInParamHandler> Map =
		{
			{ BuiltInParameters::Volume,         &FSubsonicGenerator::SetVolume },
			{ BuiltInParameters::PitchShift,     &FSubsonicGenerator::SetPitchShift },
			{ BuiltInParameters::HighpassCutoff, &FSubsonicGenerator::SetHighpassCutoff },
			{ BuiltInParameters::LowpassCutoff,  &FSubsonicGenerator::SetLowpassCutoff },
			{ BuiltInParameters::StartTime,      &FSubsonicGenerator::SetStartTime },
			{ BuiltInParameters::StopTime,       &FSubsonicGenerator::SetStopTime },
			{ BuiltInParameters::AttackTime,     &FSubsonicGenerator::SetAttackTime },
			{ BuiltInParameters::DecayTime,      &FSubsonicGenerator::SetDecayTime },
			{ BuiltInParameters::ReleaseTime,    &FSubsonicGenerator::SetReleaseTime },
		};
		return Map;
	}

	bool FSubsonicGenerator::IsBuiltInParameter(FName Name)
	{
		return GetBuiltInParams().Contains(Name);
	}

	FSubsonicGenerator::FSubsonicGenerator(TSharedRef<FWaveGenerator> InWave, float InSampleRate, bool bInLoop)
		: InnerGenerator(InWave)
		, WaveGenerator(InWave)
		, bGraphReady(true) // Wave path: no graph to wait for.
		, SampleRate(InSampleRate)
		, bLoop(bInLoop)
	{
		InitDSP();
	}

	FSubsonicGenerator::FSubsonicGenerator(ISoundGeneratorPtr InMetaSoundGenerator, float InSampleRate)
		: InnerGenerator(InMetaSoundGenerator)
		, bGraphReady(false) // Will be set true by the graph-set callback.
		, SampleRate(InSampleRate)
	{
		TSharedPtr<Metasound::FMetasoundGenerator, ESPMode::ThreadSafe> MSGen =
			StaticCastSharedPtr<Metasound::FMetasoundGenerator>(InMetaSoundGenerator);
		if (MSGen.IsValid())
		{
			MetaSoundGeneratorWeak = MSGen;

			// Register for notification when the MetaSound graph is compiled and ready.
			// If the graph is already built, AddGraphSetCallback fires immediately.
			GraphSetCallbackHandle = MSGen->AddGraphSetCallback(
				Metasound::FOnSetGraph::FDelegate::CreateLambda([this]()
				{
					bGraphReady.store(true, std::memory_order_release);
				}));
		}
		else
		{
			bGraphReady.store(true, std::memory_order_relaxed);
		}

		InitDSP();
	}

	FSubsonicGenerator::~FSubsonicGenerator()
	{
		if (GraphSetCallbackHandle.IsValid())
		{
			if (TSharedPtr<Metasound::FMetasoundGenerator, ESPMode::ThreadSafe> MSGen = MetaSoundGeneratorWeak.Pin())
			{
				MSGen->RemoveGraphSetCallback(GraphSetCallbackHandle);
			}
		}
	}

	void FSubsonicGenerator::InitDSP()
	{
		const int32 NumCh = InnerGenerator->GetNumChannels();

		HighpassFilter.Init(SampleRate, NumCh, Audio::EBiquadFilter::Highpass, 0.0f);
		HighpassFilter.SetEnabled(false);

		LowpassFilter.Init(SampleRate, NumCh, Audio::EBiquadFilter::Lowpass, SampleRate * 0.5f);
		LowpassFilter.SetEnabled(false);

		Resampler = MakeUnique<Audio::FRuntimeResampler>(NumCh);
		Resampler->SetFrameRatio(1.0f);
	}

	void FSubsonicGenerator::ApplyParameters(const FGeneratorSourceParameterStore& Store)
	{
		const UPropertyBag* BagStruct = Store.Parameters.GetPropertyBagStruct();
		if (!BagStruct)
		{
			return;
		}

		// Defer until the graph is ready (matters only for MetaSound paths; the wave path sets
		// bGraphReady=true in its constructor). Once ready, OnGenerateAudio drains DeferredParams.
		const bool bIsGraphReady = bGraphReady.load(std::memory_order_acquire);

		// If the graph went ready since values were deferred, then they apply first, since these are newer.
		if (bIsGraphReady)
		{
			ApplyDeferredParameters();
		}

		const TMap<FName, FBuiltInParamHandler>& BuiltInParams = GetBuiltInParams();

		// The bag arrives pre-filtered by FInstanceSources::ApplyParameters: it only contains
		// built-in DSP names that the MetaSound graph (if any) does NOT also expose. Anything
		// else flowed through the parameter transmitter instead.
		for (const FPropertyBagPropertyDesc& Desc : BagStruct->GetPropertyDescs())
		{
			float FloatValue = 0.0f;
			if (!GeneratorPrivate::TryGetBagFloat(Store.Parameters, Desc, FloatValue))
			{
				continue;
			}

			if (const FBuiltInParamHandler* Handler = BuiltInParams.Find(Desc.Name))
			{
				if (bIsGraphReady)
				{
					(this->**Handler)(FloatValue);
				}
				else
				{
					DeferParameter(Desc.Name, FloatValue);
				}
			}
		}
	}

	void FSubsonicGenerator::ApplyLevels(const SoundContainer::FGeneratorLevels& Levels)
	{
		using SoundContainer::ELevels;

		// The stacked values are plain values the handlers read, so they take the update at once.
		StackedVolumeDecibels = EnumHasAnyFlags(Levels.EntryLevels, ELevels::Volume) ? Levels.EntryVolume : StackedVolumeDecibels;
		StackedPitchSemitones = EnumHasAnyFlags(Levels.EntryLevels, ELevels::PitchShift) ? Levels.EntryPitchShift : StackedPitchSemitones;
		StackedLowpassHertz = EnumHasAnyFlags(Levels.EntryLevels, ELevels::LowpassCutoff) ? Levels.EntryLowpassCutoff : StackedLowpassHertz;
		StackedHighpassHertz = EnumHasAnyFlags(Levels.EntryLevels, ELevels::HighpassCutoff) ? Levels.EntryHighpassCutoff : StackedHighpassHertz;

		const bool bIsGraphReady = bGraphReady.load(std::memory_order_acquire);
		if (bIsGraphReady)
		{
			ApplyDeferredParameters();
		}

		// Each level either moved re-applies its shared value, which stacks with the stacked one: the update's if the shared
		// value moved, and otherwise the one the handler last took, which a Set Parameters after the play can have set.
		struct FLevelValues
		{
			ELevels Level;
			FName Name;
			float Shared;
			float LastShared;
		};
		const FLevelValues LevelValues[] =
		{
			{ ELevels::Volume, BuiltInParameters::Volume, Levels.Volume, SharedVolumeDecibels },
			{ ELevels::PitchShift, BuiltInParameters::PitchShift, Levels.PitchShift, SharedPitchSemitones },
			{ ELevels::LowpassCutoff, BuiltInParameters::LowpassCutoff, Levels.LowpassCutoff, SharedLowpassHertz },
			{ ELevels::HighpassCutoff, BuiltInParameters::HighpassCutoff, Levels.HighpassCutoff, SharedHighpassHertz }
		};
		const TMap<FName, FBuiltInParamHandler>& BuiltInParams = GetBuiltInParams();
		for (const FLevelValues& Values : LevelValues)
		{
			const bool bSharedMoved = EnumHasAnyFlags(Levels.SharedLevels, Values.Level);
			if (!bSharedMoved && !EnumHasAnyFlags(Levels.EntryLevels, Values.Level))
			{
				continue;
			}

			const float Shared = bSharedMoved ? Values.Shared : Values.LastShared;
			if (!bIsGraphReady)
			{
				// A shared value waiting for the graph applies with the new stacked value once it is ready.
				const bool bIsDeferred = DeferredParams.ContainsByPredicate([&Values](const TPair<FName, float>& Deferred)
				{
					return Deferred.Key == Values.Name;
				});
				if (bSharedMoved || !bIsDeferred)
				{
					DeferParameter(Values.Name, Shared);
				}
			}
			else if (const FBuiltInParamHandler* Handler = BuiltInParams.Find(Values.Name))
			{
				(this->**Handler)(Shared);
			}
		}
	}

	void FSubsonicGenerator::DeferParameter(const FName Name, const float Value)
	{
		for (TPair<FName, float>& Deferred : DeferredParams)
		{
			if (Deferred.Key == Name)
			{
				Deferred.Value = Value;
				return;
			}
		}
		DeferredParams.Emplace(Name, Value);
	}

	void FSubsonicGenerator::ApplyDeferredParameters()
	{
		if (DeferredParams.IsEmpty())
		{
			return;
		}

		const TMap<FName, FBuiltInParamHandler>& BuiltInParams = GetBuiltInParams();
		for (const TPair<FName, float>& Deferred : DeferredParams)
		{
			if (const FBuiltInParamHandler* Handler = BuiltInParams.Find(Deferred.Key))
			{
				(this->**Handler)(Deferred.Value);
			}
		}
		DeferredParams.Reset();
	}

	void FSubsonicGenerator::SetVolume(float dB)
	{
		SharedVolumeDecibels = dB;
		VolumeLinear = Audio::ConvertToLinear(UE::SoundContainer::StackDecibels(dB, StackedVolumeDecibels));
	}

	void FSubsonicGenerator::SetPitchShift(float SharedSemitones)
	{
		SharedPitchSemitones = SharedSemitones;
		constexpr int32 PitchShiftInterpolationFrames = 64;
		const float Semitones = UE::SoundContainer::StackSemitones(SharedSemitones, StackedPitchSemitones);

		// Within what the resampler takes, which refuses any other ratio and keeps its last. A shared pitch from Set
		// Parameters, which no knob bounds, can reach past it, and a selector wave's own pitch stacks on that.
		const float Ratio = FMath::Clamp(FMath::Pow(2.0f, Semitones / 12.0f), Audio::FRuntimeResampler::MinFrameRatio, Audio::FRuntimeResampler::MaxFrameRatio);
		Resampler->SetFrameRatio(Ratio, PitchShiftInterpolationFrames);
		PitchRatio = Ratio;
		if (!FMath::IsNearlyZero(Semitones))
		{
			bPitchShiftActive = true;
		}
	}

	void FSubsonicGenerator::SetHighpassCutoff(float SharedFreqHz)
	{
		SharedHighpassHertz = SharedFreqHz;
		const float FreqHz = UE::SoundContainer::StackHighpassCutoff(SharedFreqHz, StackedHighpassHertz);
		if (FreqHz <= 0.0f)
		{
			HighpassFilter.SetEnabled(false);
		}
		else
		{
			HighpassFilter.SetEnabled(true);
			HighpassFilter.SetFrequency(FreqHz);
		}
	}

	void FSubsonicGenerator::SetLowpassCutoff(float SharedFreqHz)
	{
		SharedLowpassHertz = SharedFreqHz;
		const float FreqHz = UE::SoundContainer::StackLowpassCutoff(SharedFreqHz, StackedLowpassHertz);
		if (FreqHz <= 0.0f || FreqHz >= SampleRate * 0.5f)
		{
			LowpassFilter.SetEnabled(false);
		}
		else
		{
			LowpassFilter.SetEnabled(true);
			LowpassFilter.SetFrequency(FreqHz);
		}
	}

	void FSubsonicGenerator::SetStartTime(float Seconds)
	{
		// Seeking under an audible sound would jump it.
		if (!bHasOnsetStarted)
		{
			StartTimeSec = FMath::Max(0.0f, Seconds);
		}
	}

	void FSubsonicGenerator::SetStopTime(float Seconds)
	{
		// A loop plays the whole wave, so it never reaches the window's end.
		StopTimeSec = FMath::Max(0.0f, Seconds);
	}

	void FSubsonicGenerator::SetAttackTime(float Seconds)
	{
		// Restarting the ramp now would drop an audible sound to silence.
		if (bHasOnsetStarted)
		{
			return;
		}

		if (Seconds > 0.0f)
		{
			AttackGain = 0.0f;
			AttackGainDelta = 1.0f / (Seconds * SampleRate);
		}
		else
		{
			AttackGain = 1.0f;
			AttackGainDelta = 0.0f;
		}
	}

	void FSubsonicGenerator::SetDecayTime(float Seconds)
	{
		DecayTimeSec = FMath::Max(0.0f, Seconds);
	}

	void FSubsonicGenerator::SetReleaseTime(float Seconds)
	{
		if (FMath::IsNearlyZero(ReleaseGainDelta))
		{
			ReleaseTimeSec = Seconds;
		}
	}

	float FSubsonicGenerator::GetDecayGain(float RemainingSeconds) const
	{
		if (DecayTimeSec <= 0.0f || !WaveGenerator.IsValid())
		{
			return 1.0f;
		}

		return FMath::Clamp(RemainingSeconds / DecayTimeSec, 0.0f, 1.0f);
	}

	float FSubsonicGenerator::GetOutputPlaybackSeconds() const
	{
		// The player's position runs ahead by what was decoded but not yet output: the block carry-over and, while a
		// pitch shift runs, the resampler's unconsumed input. Both hold inner frames at the output rate, a frame each
		// of the wave's time.
		const int32 NumChannels = InnerGenerator->GetNumChannels();
		const int32 NumBufferedFrames = NumChannels > 0 ? (InnerLeftover.Num() + ResampleInputBuffer.Num()) / NumChannels : 0;
		return WaveGenerator->GetPlaybackSeconds() - NumBufferedFrames / SampleRate;
	}

	float FSubsonicGenerator::GetRemainingWindowSeconds() const
	{
		if (!WaveGenerator.IsValid() || bLoop)
		{
			return TNumericLimits<float>::Max();
		}

		const float DurationSeconds = WaveGenerator->GetDurationSeconds();
		const float EndSeconds = StopTimeSec > 0.0f ? FMath::Min(StopTimeSec, DurationSeconds) : DurationSeconds;
		return EndSeconds - GetOutputPlaybackSeconds();
	}

	void FSubsonicGenerator::SetSource(TWeakPtr<Audio::IAudioMixerGeneratorSource> InSource)
	{
		Source = InSource;
	}

	void FSubsonicGenerator::SetStackedValues(const FSoundContainerEntryPlaybackData& InStackedValues)
	{
		StackedVolumeDecibels = InStackedValues.Volume;
		StackedPitchSemitones = InStackedValues.PitchShift;
		StackedHighpassHertz = InStackedValues.HighpassCutoff;
		StackedLowpassHertz = InStackedValues.LowpassCutoff;
	}

	void FSubsonicGenerator::Play()
	{
		if (TSharedPtr<Audio::IAudioMixerGeneratorSource> SourcePtr = Source.Pin())
		{
			SourcePtr->Play();
		}
	}

	void FSubsonicGenerator::Stop(TOptional<float> ReleaseTimeOverride)
	{
		if (ReleaseGainDelta != 0.0f)
		{
			return;
		}

		const float StopReleaseTimeSec = ReleaseTimeOverride.Get(ReleaseTimeSec);
		if (StopReleaseTimeSec > 0.0f)
		{
			// Begin the release. Once it completes, IsFinished is true and the mixer ends the source.
			ReleaseGainDelta = 1.0f / (StopReleaseTimeSec * SampleRate);
			return;
		}

		// Immediate stop.
		if (TSharedPtr<Audio::IAudioMixerGeneratorSource> SourcePtr = Source.Pin())
		{
			SourcePtr->Stop();
			Source.Reset();
		}
	}

	int32 FSubsonicGenerator::GenerateFromInner(float* Dest, int32 NumSamples)
	{
		// Only the MetaSound path renders whole blocks and returns 0 for a sub-block request, so it
		// needs reconciliation. A valid MetaSoundGeneratorWeak identifies that path and stays valid
		// for the generator's lifetime because InnerGenerator co-owns the same object. The wave path
		// satisfies any request in a single call and passes straight through.
		if (!MetaSoundGeneratorWeak.IsValid())
		{
			return InnerGenerator->OnGenerateAudio(Dest, NumSamples);
		}

		int32 NumWritten = 0;

		// Drain samples carried over from a previous fetch first.
		if (InnerLeftover.Num() > 0)
		{
			const int32 NumFromLeftover = FMath::Min(InnerLeftover.Num(), NumSamples);
			FMemory::Memcpy(Dest, InnerLeftover.GetData(), NumFromLeftover * sizeof(float));
			NumWritten += NumFromLeftover;

			const int32 NumLeftoverRemaining = InnerLeftover.Num() - NumFromLeftover;
			if (NumLeftoverRemaining > 0)
			{
				FMemory::Memmove(InnerLeftover.GetData(), InnerLeftover.GetData() + NumFromLeftover, NumLeftoverRemaining * sizeof(float));
			}
			InnerLeftover.SetNum(NumLeftoverRemaining, EAllowShrinking::No);
		}

		// One inner block in samples. Requesting fewer renders nothing and trips the inner
		// generator's block-size assertion, so never ask for less than this.
		const int32 BlockSizeSamples = FMath::Max(1, InnerGenerator->GetDesiredNumSamplesToRenderPerCallback());

		while (NumWritten < NumSamples)
		{
			const int32 NumNeeded = NumSamples - NumWritten;

			if (NumNeeded >= BlockSizeSamples)
			{
				// Render as many whole blocks as fit straight into the destination.
				const int32 NumBlockAligned = (NumNeeded / BlockSizeSamples) * BlockSizeSamples;
				const int32 NumProduced = InnerGenerator->OnGenerateAudio(Dest + NumWritten, NumBlockAligned);
				NumWritten += NumProduced;
				if (NumProduced < NumBlockAligned)
				{
					// Inner generator finished mid-request.
					break;
				}
			}
			else
			{
				// Sub-block remainder: render one whole block into scratch, copy what is needed,
				// and carry the rest over to the next fetch.
				InnerScratch.SetNumUninitialized(BlockSizeSamples, EAllowShrinking::No);
				const int32 NumProduced = InnerGenerator->OnGenerateAudio(InnerScratch.GetData(), BlockSizeSamples);
				if (NumProduced <= 0)
				{
					break;
				}

				const int32 NumToCopy = FMath::Min(NumNeeded, NumProduced);
				FMemory::Memcpy(Dest + NumWritten, InnerScratch.GetData(), NumToCopy * sizeof(float));
				NumWritten += NumToCopy;

				if (NumProduced > NumToCopy)
				{
					InnerLeftover.Append(InnerScratch.GetData() + NumToCopy, NumProduced - NumToCopy);
				}
			}
		}

		return NumWritten;
	}

	int32 FSubsonicGenerator::OnGenerateAudio(float* OutAudio, int32 InNumSamples)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FSubsonicGenerator::OnGenerateAudio);
		LLM_SCOPE_BYTAG(Audio_Subsonic);

		// Apply deferred params once graph becomes ready.
		if (bGraphReady.load(std::memory_order_acquire))
		{
			ApplyDeferredParameters();

			// A graph that is not ready renders silence, so the onset is the first block after it is.
			if (!bHasOnsetStarted && WaveGenerator.IsValid())
			{
				if (StartTimeSec > 0.0f)
				{
					WaveGenerator->SeekToSeconds(StartTimeSec);
				}

				// A loop plays the whole wave, from its top on every pass after the first, as Play Sound's does.
				if (bLoop)
				{
					bLoop = WaveGenerator->SetLoopWindow(0.0f, 0.0f);
				}
			}
			bHasOnsetStarted = true;
		}

		// Read before the block advances the wave.
		const float RemainingWindowStart = GetRemainingWindowSeconds();
		const float DecayStart = GetDecayGain(RemainingWindowStart);

		const int32 NumChannels = InnerGenerator->GetNumChannels();
		const int32 NumFrames = (NumChannels > 0) ? (InNumSamples / NumChannels) : InNumSamples;

		int32 Result = 0;

		// Signal chain: InnerGenerator -> [Resample/PitchShift] -> [Highpass] -> [Lowpass] -> Volume -> Output
		if (bPitchShiftActive)
		{
			// Pitch shift active: generate more/fewer inner samples, then resample to output size.
			const int32 NumInputFrames = Resampler->GetNumInputFramesNeededToProduceOutputFrames(NumFrames);
			int32 NumInputSamples = NumInputFrames * NumChannels;

			const int32 LeftoverSamples = ResampleInputBuffer.Num();
			ResampleInputBuffer.SetNumUninitialized(FMath::Max(LeftoverSamples, NumInputSamples));
			if (NumInputSamples > LeftoverSamples)
			{
				NumInputSamples = LeftoverSamples + GenerateFromInner(ResampleInputBuffer.GetData() + LeftoverSamples, NumInputSamples - LeftoverSamples);
			}
			else
			{
				NumInputSamples = LeftoverSamples;
			}

			int32 InputFramesConsumed = 0;
			int32 OutputFramesProduced = 0;
			Resampler->ProcessInterleaved(
				TArrayView<const float>(ResampleInputBuffer.GetData(), NumInputSamples),
				TArrayView<float>(OutAudio, InNumSamples),
				InputFramesConsumed,
				OutputFramesProduced);

			const int32 ProducedSamples = OutputFramesProduced * NumChannels;
			Result = ProducedSamples;

			// Save leftover frames for next run.
			const int32 InputSamplesConsumed = InputFramesConsumed * NumChannels;
			const int32 NewLeftoverSamples = NumInputSamples - InputSamplesConsumed;
			if (NewLeftoverSamples > 0)
			{
				FMemory::Memmove(ResampleInputBuffer.GetData(), ResampleInputBuffer.GetData() + InputSamplesConsumed, NewLeftoverSamples * sizeof(float));
			}
			ResampleInputBuffer.SetNum(NewLeftoverSamples, EAllowShrinking::No);
		}
		else
		{
			Result = GenerateFromInner(OutAudio, InNumSamples);
		}

		// Apply filters in-place (no-op when disabled).
		HighpassFilter.ProcessAudio(OutAudio, InNumSamples, OutAudio);
		LowpassFilter.ProcessAudio(OutAudio, InNumSamples, OutAudio);

		// Apply volume and every envelope stage in a single pass via SIMD-optimized ramp.
		{
			const float AttackStart = AttackGain;
			if (AttackGainDelta != 0.0f)
			{
				// On the wave path the ramp follows the wave rather than the clock, as the decay does, so at any pitch
				// both span the part of the wave their times describe.
				const float AttackFrames = WaveGenerator.IsValid() ? NumFrames * PitchRatio : static_cast<float>(NumFrames);
				AttackGain = FMath::Min(1.0f, AttackGain + AttackGainDelta * AttackFrames);
			}

			const float ReleaseStart = ReleaseGain;
			if (ReleaseGainDelta != 0.0f)
			{
				ReleaseGain = FMath::Max(0.0f, ReleaseGain - ReleaseGainDelta * NumFrames);
			}

			const float RemainingWindowEnd = GetRemainingWindowSeconds();
			const float StartGain = VolumeLinear * AttackStart * DecayStart * ReleaseStart;
			const float EndGain = VolumeLinear * AttackGain * GetDecayGain(RemainingWindowEnd) * ReleaseGain;
			if (StartGain != 1.0f || EndGain != 1.0f)
			{
				Audio::ArrayFade(TArrayView<float>(OutAudio, InNumSamples), StartGain, EndGain);
			}

			// The block ran past the window's end: silence the frames after it, so the cut lands on the sample
			// rather than the block.
			if (RemainingWindowEnd <= 0.0f && NumChannels > 0)
			{
				const int32 NumFramesInWindow = FMath::Clamp(FMath::CeilToInt32(RemainingWindowStart * SampleRate / PitchRatio), 0, NumFrames);
				FMemory::Memzero(OutAudio + NumFramesInWindow * NumChannels, (InNumSamples - NumFramesInWindow * NumChannels) * sizeof(float));
				bHasReachedStop = true;
			}
		}

		return Result;
	}

	int32 FSubsonicGenerator::GetNumChannels() const
	{
		return InnerGenerator->GetNumChannels();
	}

	bool FSubsonicGenerator::IsFinished() const
	{
		return ReleaseGain <= 0.0f || bHasReachedStop || InnerGenerator->IsFinished();
	}

} // namespace UE::Subsonic
