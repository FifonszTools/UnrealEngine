// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DSP/Filter.h"
#include "DSP/RuntimeResampler.h"
#include "MetasoundGenerator.h"
#include "Misc/Optional.h"
#include "Sound/SoundGenerator.h"
#include "SubsonicGeneratorSourceParameterStore.h"
#include "SubsonicSoundContainer.h"

#include <atomic>

namespace Audio { class IAudioMixerGeneratorSource; }

namespace UE::Subsonic
{
	class FWaveGenerator;
	struct FSubsonicParameterStore;

	/**
	 * Wrapper ISoundGenerator owning either an FWaveGenerator (pure wave player) or the generator
	 * returned by UMetaSoundSource, and applying the built-in DSP chain on top of whatever the
	 * inner generator produces:
	 *
	 *     Inner -> [Resample] -> [Highpass] -> [Lowpass] -> Volume * AttackGain * DecayGain * ReleaseGain -> Output
	 *
	 * THREADING. Audio state belongs to the audio render thread: Play, Stop and ApplyParameters are
	 * reached only through FSubsonicRelay, which batches a game tick's commands into a single hop
	 * and holds each target by shared pointer so it cannot be destroyed mid-flight. SetSource and
	 * SetStackedValues are the game-thread surface. Fields commented render-thread only have no
	 * synchronization. bGraphReady is atomic. Source is set on the game thread before the relay
	 * carries the Play command; after that only the render thread uses it.
	 *
	 * Parameter handling. ApplyParameters only ever sees built-in DSP entries; anything the
	 * MetaSound consumes as an input was routed to the parameter transmitter upstream, which reads
	 * the inputs from the asset, so this holds before the graph is ready too. Volume,
	 * PitchShift and the two cutoffs stack with the sound's own values SetStackedValues stored before
	 * playback (a selector entry's), so a live write moves what every sound shares and keeps what is
	 * this sound's. Volume is
	 * interpreted as Decibels (dB), not linear gain. PitchShift sets a resampler ratio and latches
	 * bPitchShiftActive, which is never cleared -- returning to zero leaves the resampling path
	 * engaged at a 1.0 ratio. LowpassCutoff disables at or above Nyquist rather than clamping.
	 * StartTime and StopTime bound the part of a wave that plays: the first block seeks to StartTime,
	 * and playback ends at StopTime (0 plays to the end), cut on the output sample. The window and the
	 * decay read the wave's position as heard: the wave player's position less the frames decoded but
	 * not yet output, which wait in the resampler's input while a pitch shift runs. AttackTime fades
	 * in from the onset and DecayTime fades out up to the window's end, whether or not the source is
	 * stopped.
	 * On the wave path the window and both fades are measured along the wave, so a pitch shift speeds
	 * or slows them with the playback; ReleaseTime runs on the clock. The cut lands on the frame at
	 * the window's end under a steady pitch, stacked or not. A PitchShift write takes the new ratio at
	 * once while the resampler ramps to it over 64 frames, so a cut in the block of such a write lands
	 * up to half the ramp early when the pitch rises, and late when it falls: about 97 frames for two
	 * octaves down. A looping wave plays the whole wave, going back from its end to its top until it is
	 * stopped, so StartTime applies to the first pass only and the loop has no window end, decay or cut.
	 * StartTime and AttackTime are ignored once the first graph-ready block renders, so a live write
	 * cannot seek or restart the ramp under a playing sound. A MetaSound has no timeline to seek and
	 * no end known ahead, so the MetaSound path has no window and no decay. ReleaseTime is ignored
	 * while a release is already running, so a late write cannot retime it.
	 *
	 * Graph readiness. A MetaSound graph may not exist when parameters arrive, so ApplyParameters and
	 * ApplyLevels keep the last value of each built-in name in DeferredParams, which takes no allocation,
	 * and OnGenerateAudio, or the first write after, applies them once the graph goes ready. A later
	 * write can carry only the values that changed, so every name keeps its own last value.
	 *
	 * Block reconciliation. The MetaSound path renders whole blocks and returns nothing for a
	 * sub-block request, while the mixer asks for arbitrary sizes, so GenerateFromInner drains
	 * carry-over, renders whole blocks straight to the destination, and renders one full block into
	 * scratch for a remainder. Never request less than a full block from the inner generator: it
	 * produces nothing and trips its own assertion. The wave path passes straight through. When
	 * pitch shift is active a second, independent carry-over buffer stacks on top for the
	 * resampler, and the callback legitimately returns fewer samples than requested.
	 *
	 * Completion. Stop begins a release over the stop's own release time when it carries one, else
	 * over ReleaseTime, and returns immediately if a release is already running; with no release time
	 * it stops at once. When the release finishes, playback reaches StopTime or the inner generator
	 * ends, IsFinished turns true and the mixer ends the source after that block; the data store
	 * reaps it once IAudioMixerGeneratorSource::IsDone says so. OnGenerateAudio never stops the
	 * source itself, because it runs inside the mixer's render step for that source.
	 */
	class FSubsonicGenerator : public ISoundGenerator
	{
	public:
		// Wave path: inner generator is an FWaveGenerator (pure wave player).
		explicit FSubsonicGenerator(TSharedRef<FWaveGenerator> InWave, float InSampleRate, bool bInLoop = false);

		// MetaSound path: inner generator is an FMetasoundGenerator (returned by UMetaSoundSource).
		explicit FSubsonicGenerator(ISoundGeneratorPtr InMetaSoundGenerator, float InSampleRate);

		virtual ~FSubsonicGenerator() override;

		//~ Begin ISoundGenerator
		virtual int32 OnGenerateAudio(float* OutAudio, int32 InNumSamples) override;
		virtual int32 GetNumChannels() const override;
		virtual bool IsFinished() const override;
		//~ End ISoundGenerator

		// Audio render thread: apply named parameters from the store to the built-in DSP handlers (Volume,
		// PitchShift, HighpassCutoff, LowpassCutoff, StartTime, StopTime, AttackTime, DecayTime, ReleaseTime).
		// Names the MetaSound consumes as inputs are filtered out upstream by
		// FInstanceSources::ApplyParameters, so this method only ever sees DSP entries.
		void ApplyParameters(const FGeneratorSourceParameterStore& Store);

		// Audio render thread: applies a live update's level, pitch and filters, the stacked values first when the update has
		// them, then each shared value, which stacks with them, as Volume and its siblings in ApplyParameters do.
		void ApplyLevels(const SoundContainer::FGeneratorLevels& Levels);

		// Audio render thread: applies the last value of each built-in name that arrived while the graph was not ready.
		void ApplyDeferredParameters();

		// Whether ApplyParameters has a DSP handler for Name, which is one of BuiltInParameters.
		static bool IsBuiltInParameter(FName Name);

		// Game thread: associates the GeneratorSource this generator plays and stops.
		void SetSource(TWeakPtr<Audio::IAudioMixerGeneratorSource> InSource);

		// Game thread, before any relay command reaches the generator: the level, pitch and filter values of the sound's own,
		// which every Volume, PitchShift, HighpassCutoff and LowpassCutoff after it stacks with (see
		// UE::SoundContainer::StackDecibels and its siblings).
		void SetStackedValues(const FSoundContainerEntryPlaybackData& InStackedValues);

		// Render thread, via the relay. A set ReleaseTimeOverride replaces ReleaseTime for this stop.
		void Play();
		void Stop(TOptional<float> ReleaseTimeOverride = { });

	private:
		using FBuiltInParamHandler = void (FSubsonicGenerator::*)(float);
		static const TMap<FName, FBuiltInParamHandler>& GetBuiltInParams();

		// Built-in parameter handlers.
		void SetVolume(float dB);
		void SetPitchShift(float Semitones);
		void SetHighpassCutoff(float FreqHz);
		void SetLowpassCutoff(float FreqHz);
		void SetStartTime(float Seconds);
		void SetStopTime(float Seconds);
		void SetAttackTime(float Seconds);
		void SetDecayTime(float Seconds);
		void SetReleaseTime(float Seconds);

		// Render thread: the decay's gain with RemainingSeconds of the window left; 1 without a decay or a wave.
		float GetDecayGain(float RemainingSeconds) const;

		// Render thread: the wave's position as heard, in source seconds. Wave path only.
		float GetOutputPlaybackSeconds() const;

		// Render thread: source seconds left before the wave's window ends, as heard; unbounded off the wave path and
		// while looping.
		float GetRemainingWindowSeconds() const;

		// Initializes DSP state (filters, resampler) after InnerGenerator is set.
		void InitDSP();

		// Fetches NumSamples of interleaved audio from InnerGenerator into Dest, reconciling the
		// caller's arbitrary request size against the inner generator's block size.
		int32 GenerateFromInner(float* Dest, int32 NumSamples);

		ISoundGeneratorPtr InnerGenerator;

		// InnerGenerator again on the wave path, kept typed so the decay can ask how much of the wave is left.
		// Null on the MetaSound path.
		TSharedPtr<FWaveGenerator> WaveGenerator;

		// Samples fetched from InnerGenerator beyond what a call consumed, drained first on the
		// next fetch. Always smaller than one inner block. Render thread only.
		TArray<float> InnerLeftover;

		// Scratch space for rendering a single inner block when satisfying a sub-block remainder.
		// Render thread only.
		TArray<float> InnerScratch;

		// Non-null for MetaSound path only.
		TWeakPtr<Metasound::FMetasoundGenerator, ESPMode::ThreadSafe> MetaSoundGeneratorWeak;

		// True once the MetaSound graph has been built and its inputs are available.
		// Set via AddGraphSetCallback; always true for wave generators.
		std::atomic<bool> bGraphReady{ false };

		// Handle for the graph-set callback, unregistered in the destructor.
		FDelegateHandle GraphSetCallbackHandle;

		// The last value of each built-in name that arrived while the MetaSound graph was not yet ready, in the order the names
		// first arrived. Applied and cleared once bGraphReady becomes true. Holds no more than the built-in names, inline.
		TArray<TPair<FName, float>, TInlineAllocator<9>> DeferredParams;

		// Keeps Value as the last of Name to apply once the graph is ready.
		void DeferParameter(FName Name, float Value);

		// Current volume as linear gain. Updated from the "Volume" parameter (interpreted as dB).
		// 0 dB = 1.0 linear (unity gain). Render thread only.
		float VolumeLinear = 1.0f;

		// The sound's own values the built-in level, pitch and filter handlers stack with; neutral unless SetStackedValues
		// set them. Render thread only after the first relay command.
		float StackedVolumeDecibels = 0.0f;
		float StackedPitchSemitones = 0.0f;
		float StackedHighpassHertz = 0.0f;
		float StackedLowpassHertz = 0.0f;

		// The shared level, pitch and filter values the handlers last took, which a live update that moves only the stacked
		// values applies again with them (see ApplyLevels). Render thread only.
		float SharedVolumeDecibels = 0.0f;
		float SharedPitchSemitones = 0.0f;
		float SharedHighpassHertz = 0.0f;
		float SharedLowpassHertz = 0.0f;

		// Cached sample rate from the audio device.
		float SampleRate = 0.0f;

		// DSP processors applied in the signal chain after the inner generator.
		Audio::FBiquadFilter HighpassFilter;
		Audio::FBiquadFilter LowpassFilter;

		// Pitch shifting via resampling. PitchRatio is source frames per output frame. Render thread only.
		TUniquePtr<Audio::FRuntimeResampler> Resampler;
		TArray<float> ResampleInputBuffer;
		float PitchRatio = 1.0f;
		bool bPitchShiftActive = false;

		// Release envelope state. Render thread only.
		// ReleaseGainDelta > 0 means a release is in progress; ReleaseGain <= 0 means it has completed.
		float ReleaseTimeSec = 0.0f;
		float ReleaseGain = 1.0f;
		float ReleaseGainDelta = 0.0f;

		// Attack envelope state, kept apart from the release's so completion reads ReleaseGain alone.
		// AttackGain rises by AttackGainDelta per frame until it reaches 1. Render thread only.
		float AttackGain = 1.0f;
		float AttackGainDelta = 0.0f;

		// Length of the fade over the end of the window; 0 plays the tail at full level. Render thread only.
		float DecayTimeSec = 0.0f;

		// The part of the wave that plays, in source seconds; a StopTimeSec of 0 plays to the end. Set once
		// playback passes StopTimeSec, which finishes the generator. Render thread only.
		float StartTimeSec = 0.0f;
		float StopTimeSec = 0.0f;
		bool bHasReachedStop = false;

		// Set by the first graph-ready block, after which StartTime and AttackTime are ignored. Render thread only.
		bool bHasOnsetStarted = false;

		// Wave path only, set at construction: the whole wave loops from the onset on. The onset clears it for a wave that
		// cannot loop, which then plays once with its window and decay. Render thread only after construction.
		bool bLoop = false;

		// Non-owning pointer to the associated GeneratorSource. Set on the game thread
		// at creation, before the relay carries the Play command; render thread only after that.
		TWeakPtr<Audio::IAudioMixerGeneratorSource> Source;
	};

} // namespace UE::Subsonic
