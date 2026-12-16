// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "StandardDataStores/SubsonicActiveSoundInstance.h"

#include "ActiveSound.h"
#include "Audio/ActorSoundParameterInterface.h"
#include "AudioDevice.h"
#include "AudioDeviceManager.h"
#include "AudioThread.h"
#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformTime.h"
#include "IAudioParameterTransmitter.h"
#include "Math/UnrealMathUtility.h"
#include "Sound/SoundAttenuation.h"
#include "Sound/SoundBase.h"
#include "Sound/SoundConcurrency.h"
#include "Sound/SoundWave.h"
#include "Sound/SoundWaveProcedural.h"
#include "SubsonicSoundContainer.h"
#include "UObject/GCObject.h"


namespace UE::Subsonic
{
	namespace ActiveSoundInstancePrivate
	{
		// The feature name parameters are initialized under, which the parameter log surfaces read.
		static const FName ParameterFeatureName = "SubsonicActiveSound";
	} // namespace ActiveSoundInstancePrivate

	FSubsonicActiveSoundInstance::FSubsonicActiveSoundInstance(const ::Audio::FDeviceId InDeviceId, const FName InName, UWorld* InWorld, USceneComponent* InTransformSource
		, AActor* InOwner, ::Audio::FOnActiveSoundComplete InOnPlaybackComplete)
		: Name(InName)
		, World(InWorld)
		, TransformSource(InTransformSource)
		, Owner(InOwner)
		, DeviceId(InDeviceId)
	{
		if (InTransformSource)
		{
			Transform = InTransformSource->GetComponentTransform();
		}

		// The id exists before anything plays under it, so the completion of a first start that fails, which with no
		// audio thread is reported from inside the start itself, already has a registration to reach.
		AudioComponentID = FActiveSound::CreateComponentlessAudioComponentID();
		OnPlaybackComplete = InOnPlaybackComplete;
		if (InOnPlaybackComplete.IsBound())
		{
			::Audio::RegisterOnActiveSoundComplete(AudioComponentID, MoveTemp(InOnPlaybackComplete));
		}
	}

	FSubsonicActiveSoundInstance::~FSubsonicActiveSoundInstance()
	{
		ClearWindowEnd();

		// A completion still owed for the id, such as the stop below, has nothing left to settle.
		::Audio::UnregisterOnActiveSoundComplete(AudioComponentID);

		if (HasLivePlayback())
		{
			if (FAudioDevice* AudioDevice = GetAudioDevice())
			{
				AudioDevice->StopActiveSound(AudioComponentID);
			}
		}
	}

	void FSubsonicActiveSoundInstance::Play(const float StartTime)
	{
		StartPlayback(StartTime, 0.0f, 1.0f, ::Audio::EFaderCurve::Linear);
	}

	void FSubsonicActiveSoundInstance::FadeIn(const float Duration, const float VolumeLevel, const float StartTime, const ::Audio::EFaderCurve Curve)
	{
		StartPlayback(StartTime, Duration, VolumeLevel, Curve);
	}

	void FSubsonicActiveSoundInstance::StartPlayback(const float StartTime, const float FadeInDuration, const float FadeInVolumeLevel
		, const ::Audio::EFaderCurve FadeInCurve)
	{
		// A released instance only plays out what it already started: nothing would address a sound started now.
		if (bReleased)
		{
			return;
		}

		// The window end of the play this replaces goes with it; the caller times this play's own, once it has started.
		ClearWindowEnd();

		// A sound already playing stops first, as UAudioComponent::PlayInternal stops an active component before anything
		// else, so a play that goes on to start nothing still ends it. The replaced playback reports its own completion,
		// which the live count absorbs.
		FAudioDevice* AudioDevice = GetAudioDevice();
		if (HasLivePlayback() && AudioDevice)
		{
			AudioDevice->StopActiveSound(AudioComponentID);
		}
		bIsPlaying = false;

		// UAudioComponent::PlayInternal bails the same ways. Authored as playing, a sound the device never got would claim
		// to play with no completion ever coming back to say otherwise.
		UWorld* SoundWorld = World.Get();
		if (!Sound || !AudioDevice || (SoundWorld && !SoundWorld->bAllowAudioPlayback))
		{
			return;
		}

		SyncTransform();

		const FSoundAttenuationSettings* AttenuationSettingsToApply = nullptr;
		if (bAllowSpatialization)
		{
			// Resolved as UAudioComponent::GetAttenuationSettingsToApply resolves it: the instance's own asset, else the sound's.
			AttenuationSettingsToApply = AttenuationSettings ? &AttenuationSettings->Attenuation : Sound->GetAttenuationSettingsToApply();
		}

		float MaxDistance = 0.0f;
		float FocusFactor = 1.0f;
		AudioDevice->GetMaxDistanceAndFocusFactor(Sound, SoundWorld, Transform.GetLocation(), AttenuationSettingsToApply, MaxDistance, FocusFactor);

		const TSharedRef<FActiveSound> NewActiveSoundRef = MakeShared<FActiveSound>();
		FActiveSound& NewActiveSound = NewActiveSoundRef.Get();
		NewActiveSound.SetComponentlessAudioComponentID(AudioComponentID, Name);
		NewActiveSound.SetWorld(SoundWorld);
		NewActiveSound.SetSound(Sound);
		NewActiveSound.SetAttenuationSettingsAsset(AttenuationSettings);
		NewActiveSound.ConcurrencySet = ConcurrencySet;
		NewActiveSound.SetVolume(VolumeMultiplier);
		NewActiveSound.SetPitch(PitchMultiplier);
		NewActiveSound.Priority = Sound->Priority;
		NewActiveSound.SubtitlePriority = Sound->GetSubtitlePriority();

		// True with no component behind the id: FSubtitleManager::QueueSubtitles falls through to the subtitle display
		// when the id resolves to nothing.
		NewActiveSound.bHandleSubtitles = true;
		NewActiveSound.bLocationDefined = true;
		NewActiveSound.Transform = Transform;
		NewActiveSound.bHasAttenuationSettings = AttenuationSettingsToApply != nullptr;
		if (AttenuationSettingsToApply)
		{
			NewActiveSound.AttenuationSettings = *AttenuationSettingsToApply;
			NewActiveSound.FocusData.PriorityScale = AttenuationSettingsToApply->GetFocusPriorityScale(AudioDevice->GetGlobalFocusSettings(), FocusFactor);
		}
		NewActiveSound.MaxDistance = MaxDistance;
		NewActiveSound.RequestedStartTime = FMath::Max(0.0f, StartTime);
		NewActiveSound.bEnableLowPassFilter = bEnableLowPassFilter;
		NewActiveSound.LowPassFilterFrequency = LowPassFilterFrequency;
		NewActiveSound.bEnableHighPassFilter = bEnableHighPassFilter;
		NewActiveSound.HighPassFilterFrequency = HighPassFilterFrequency;
		NewActiveSound.bIsPaused = bIsPaused;
		NewActiveSound.bIsUISound = bIsUISound;
		NewActiveSound.bReverb = bReverb;
		NewActiveSound.bAllowSpatialization = bAllowSpatialization;
		NewActiveSound.LoopOverride = LoopOverride;
		NewActiveSound.ModulationRouting = ModulationRouting;

		// The fader is set back to silence before the fade so a start that asks for one ramps up rather than stepping.
		// Play's defaults reach full volume on the first buffer.
		::Audio::FVolumeFader& Fader = NewActiveSound.ComponentVolumeFader;
		Fader.SetVolume(0.0f);
		Fader.StartFade(FadeInVolumeLevel, FMath::Max(0.0f, FadeInDuration), FadeInCurve);

		// Counted before the device takes the sound rather than after: with no audio thread, a start the device rejects
		// reports its completion from inside AddNewActiveSound. Counted before the owner's actor sound parameters are
		// gathered, too: their Blueprint can execute actions on this instance, which must find it playing, so that a
		// release keeps it tracked and a Stop reaches it.
		const uint32 StartSerial = ++PlaybackSerial;
		++LivePlaybackCount;
		bIsPlaying = true;

		// The owner buckets owner-limited concurrency and supplies actor sound parameters, under the instance's values,
		// as UAudioComponent::PlayInternal merges them.
		TArray<FAudioParameter> SoundParameters;
		if (const AActor* OwnerActor = Owner.Get())
		{
			UActorSoundParameterInterface::Fill(OwnerActor, SoundParameters);
			NewActiveSound.SetOwner(OwnerActor);
		}

		// An action run from that call stopped this instance, started it again or released it, which overtakes this start.
		if (bReleased || PlaybackSerial != StartSerial)
		{
			AbandonStart();
			return;
		}

		TArray<FAudioParameter> InstanceParameters = Parameters;
		FAudioParameter::Merge(MoveTemp(InstanceParameters), SoundParameters);
		AudioDevice->AddNewActiveSound(NewActiveSoundRef, MoveTemp(SoundParameters));
	}

	void FSubsonicActiveSoundInstance::AbandonStart()
	{
		if (!OnPlaybackComplete.ExecuteIfBound(AudioComponentID, /*bFailedToStart*/ true))
		{
			SettlePlaybackCompleted();
		}
	}

	void FSubsonicActiveSoundInstance::Stop()
	{
		ClearWindowEnd();
		++PlaybackSerial;
		bIsPlaying = false;
		if (HasLivePlayback())
		{
			if (FAudioDevice* AudioDevice = GetAudioDevice())
			{
				AudioDevice->StopActiveSound(AudioComponentID);
			}
		}
	}

	void FSubsonicActiveSoundInstance::FadeOut(const float Duration, const float VolumeLevel, const ::Audio::EFaderCurve Curve)
	{
		// The window end stays: whichever of the two would end the sound first ends it (see EndWindow).
		AdjustVolumeInternal(Duration, VolumeLevel, /*bIsFadeOut*/ true, Curve);
	}

	bool FSubsonicActiveSoundInstance::IsLooping() const
	{
		return LoopOverride == FActiveSound::ELoopOverride::None ? (Sound && Sound->IsLooping()) : LoopOverride == FActiveSound::ELoopOverride::Loop;
	}

	float FSubsonicActiveSoundInstance::GetPlaybackRate() const
	{
		return PitchMultiplier * (Sound ? Sound->GetPitchMultiplier() : 1.0f);
	}

	void FSubsonicActiveSoundInstance::StartWindowEnd(const FSoundContainerEntryPlaybackData& Entry)
	{
		ClearWindowEnd();

		// A wave with a timeline: not a MetaSound or another procedural wave, which has none, and not one that loops, which
		// never reaches its end.
		const USoundWave* Wave = Cast<USoundWave>(Sound.Get());
		if (!bIsPlaying || !Wave || Wave->IsA<USoundWaveProcedural>() || IsLooping())
		{
			return;
		}

		// The wave's own length. GetDuration returns INDEFINITELY_LOOPING_DURATION for a looping wave, even one that
		// SetLoopOverride makes play once.
		const float WaveDuration = Wave->Duration;
		if (WaveDuration <= 0.0f || WaveDuration >= INDEFINITELY_LOOPING_DURATION)
		{
			return;
		}

		FWindowEnd& NewWindowEnd = WindowEnd.Emplace();
		NewWindowEnd.WaveDuration = WaveDuration;
		NewWindowEnd.StopTime = Entry.StopTime;
		NewWindowEnd.DecayTime = Entry.DecayTime;
		NewWindowEnd.AnchorSeconds = FPlatformTime::Seconds();

		// A wave that cannot seek plays from its top whatever start time the play asks for, as FMixerSource seeks only one
		// that can.
		NewWindowEnd.AnchorPosition = Wave->IsSeekable() ? FMath::Clamp(Entry.StartTime, 0.0f, WaveDuration) : 0.0f;
		NewWindowEnd.PlaybackRate = GetPlaybackRate();
		ScheduleWindowEnd();
	}

	void FSubsonicActiveSoundInstance::UpdateWindowEnd(const FSoundContainerEntryPlaybackData& Entry)
	{
		if (!WindowEnd.IsSet())
		{
			return;
		}

		ReanchorWindowEnd();
		WindowEnd->StopTime = Entry.StopTime;
		WindowEnd->DecayTime = Entry.DecayTime;
		WindowEnd->PlaybackRate = GetPlaybackRate();
		ScheduleWindowEnd();
	}

	void FSubsonicActiveSoundInstance::ReanchorWindowEnd()
	{
		check(WindowEnd.IsSet());

		// A held sound's wave stays where it was held.
		const double Now = FPlatformTime::Seconds();
		if (!bIsPaused)
		{
			WindowEnd->AnchorPosition += static_cast<float>(Now - WindowEnd->AnchorSeconds) * WindowEnd->PlaybackRate;
		}
		WindowEnd->AnchorSeconds = Now;
	}

	TOptional<UE::SoundContainer::FWindowEndTiming> FSubsonicActiveSoundInstance::TimeWindowEndFromNow() const
	{
		check(WindowEnd.IsSet());

		FSoundContainerEntryPlaybackData Window;
		Window.StopTime = WindowEnd->StopTime;
		Window.DecayTime = WindowEnd->DecayTime;
		const float Played = bIsPaused ? 0.0f : static_cast<float>(FPlatformTime::Seconds() - WindowEnd->AnchorSeconds) * WindowEnd->PlaybackRate;
		return UE::SoundContainer::TimeWindowEnd(Window, WindowEnd->WaveDuration, WindowEnd->AnchorPosition + Played, WindowEnd->PlaybackRate);
	}

	void FSubsonicActiveSoundInstance::ScheduleWindowEnd()
	{
		check(WindowEnd.IsSet());
		FTSTicker::RemoveTicker(WindowEnd->Timer);
		WindowEnd->Timer.Reset();

		// A held sound's wave does not move, so its window waits for the resume (see SetPaused).
		if (bIsPaused)
		{
			return;
		}

		const TOptional<UE::SoundContainer::FWindowEndTiming> Timing = TimeWindowEndFromNow();
		if (!Timing.IsSet())
		{
			// The window ends with the wave and has no fade out, so the wave plays to its own end.
			return;
		}

		// A wave already in its window's fade out begins fading at once, rather than a frame later at full level.
		if (Timing->FadeDelaySeconds <= 0.0f && Timing->FadeSeconds > 0.0f)
		{
			EndWindow(*Timing);
			return;
		}

		// Held weakly: an instance gone by then has nothing left to end. The timing is taken again when the timer fires, from
		// where the wave is then, as the ticker can fire late.
		WindowEnd->Timer = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSPLambda(AsShared(), [this](float)
		{
			if (!WindowEnd.IsSet() || !bIsPlaying)
			{
				return false;
			}

			// This ticker is done once it returns, so the reschedule or the end below must not remove it.
			WindowEnd->Timer.Reset();
			const TOptional<UE::SoundContainer::FWindowEndTiming> TimingNow = TimeWindowEndFromNow();
			if (TimingNow.IsSet() && TimingNow->FadeDelaySeconds > UE_KINDA_SMALL_NUMBER)
			{
				ScheduleWindowEnd();
			}
			else if (TimingNow.IsSet())
			{
				EndWindow(*TimingNow);
			}
			return false;
		}), Timing->FadeDelaySeconds);
	}

	void FSubsonicActiveSoundInstance::EndWindow(const UE::SoundContainer::FWindowEndTiming& Timing)
	{
		ClearWindowEnd();
		if (Timing.FadeSeconds <= 0.0f)
		{
			Stop();
			return;
		}

		FAudioDevice* AudioDevice = GetAudioDevice();
		if (!AudioDevice || !HasLivePlayback())
		{
			return;
		}

		// The window ends the sound by its end whatever else fades it, as the generator ends Play Source's window. Through
		// the fader's active duration, which the device stops the sound at, rather than AdjustVolumeInternal's rules, which
		// leave a fade to silence running however long it takes. A fade out whose active duration is no longer than this
		// fade ends the sound sooner and is left alone. The fader tells the duration it was given rather than what is left
		// of it, so a longer one gives way, even one that would have ended the sound a little sooner: the sound still ends
		// by the window's end.
		const float FadeSeconds = Timing.FadeSeconds;
		const float FadeFromLevel = Timing.FadeFromLevel;
		AudioDevice->SendCommandToActiveSounds(AudioComponentID, [FadeSeconds, FadeFromLevel](FActiveSound& ActiveSound)
		{
			::Audio::FVolumeFader& Fader = ActiveSound.ComponentVolumeFader;
			const float ActiveDuration = Fader.GetActiveDuration();
			if (ActiveDuration >= 0.0f && ActiveDuration <= FadeSeconds)
			{
				return;
			}

			if (ActiveSound.FadeOut != FActiveSound::EFadeOut::Concurrency)
			{
				ActiveSound.FadeOut = FActiveSound::EFadeOut::User;
			}
			Fader.SetActiveDuration(FadeSeconds);
			Fader.SetVolume(Fader.GetVolume() * FadeFromLevel);
			Fader.StartFade(0.0f, FadeSeconds, ::Audio::EFaderCurve::Linear);
		});
	}

	void FSubsonicActiveSoundInstance::ClearWindowEnd()
	{
		if (WindowEnd.IsSet())
		{
			FTSTicker::RemoveTicker(WindowEnd->Timer);
			WindowEnd.Reset();
		}
	}

	void FSubsonicActiveSoundInstance::AdjustVolume(const float Duration, const float VolumeLevel, const ::Audio::EFaderCurve Curve)
	{
		AdjustVolumeInternal(Duration, VolumeLevel, /*bIsFadeOut*/ false, Curve);
	}

	void FSubsonicActiveSoundInstance::AdjustVolumeInternal(float Duration, float VolumeLevel, const bool bIsFadeOut, const ::Audio::EFaderCurve Curve)
	{
		if (!bIsPlaying)
		{
			return;
		}

		Duration = FMath::Max(0.0f, Duration);
		VolumeLevel = FMath::Max(0.0f, VolumeLevel);

		// An immediate ramp to silence is a stop when the sound cannot virtualize: it has nothing to stay alive for.
		// UAudioComponent::AdjustVolumeInternal takes the same shortcut for the same reason.
		if (Sound && Sound->VirtualizationMode == EVirtualizationMode::Disabled && FMath::IsNearlyZero(Duration) && FMath::IsNearlyZero(VolumeLevel))
		{
			Stop();
			return;
		}

		FAudioDevice* AudioDevice = GetAudioDevice();
		if (!AudioDevice)
		{
			return;
		}

		// The body below is UAudioComponent::AdjustVolumeInternal's, which owns the rules about which of two competing fades wins.
		AudioDevice->SendCommandToActiveSounds(AudioComponentID, [Duration, VolumeLevel, bIsFadeOut, Curve](FActiveSound& ActiveSound)
		{
			::Audio::FVolumeFader& Fader = ActiveSound.ComponentVolumeFader;
			if (bIsFadeOut && VolumeLevel >= Fader.GetTargetVolume())
			{
				return;
			}

			const bool bIsToSilence = FMath::IsNearlyZero(VolumeLevel);
			if (ActiveSound.FadeOut == FActiveSound::EFadeOut::Concurrency)
			{
				// A concurrency fade is the device stealing the voice, and only a shorter fade to silence may cut in front of it.
				if (!bIsToSilence || Duration > Fader.GetFadeDuration())
				{
					return;
				}
			}
			else
			{
				ActiveSound.FadeOut = bIsFadeOut || bIsToSilence ? FActiveSound::EFadeOut::User : FActiveSound::EFadeOut::None;
			}

			if (bIsFadeOut || bIsToSilence)
			{
				// A negative active duration means indefinite, so it always loses to the requested one.
				const float OldActiveDuration = Fader.GetActiveDuration();
				const float NewActiveDuration = OldActiveDuration < 0.0f ? Duration : FMath::Min(OldActiveDuration, Duration);
				Fader.SetActiveDuration(NewActiveDuration);
			}

			Fader.StartFade(VolumeLevel, Duration, Curve);
		});
	}

	void FSubsonicActiveSoundInstance::SetPaused(const bool bInIsPaused)
	{
		// The window end holds with the sound: it keeps where the wave got to, and times the rest from the resume.
		if (WindowEnd.IsSet() && bInIsPaused != bIsPaused)
		{
			ReanchorWindowEnd();
			bIsPaused = bInIsPaused;
			ScheduleWindowEnd();
		}

		bIsPaused = bInIsPaused;
		if (!HasLivePlayback())
		{
			return;
		}

		FAudioDevice* AudioDevice = GetAudioDevice();
		if (!AudioDevice)
		{
			return;
		}

		// PauseActiveSound expects the audio thread, which is why UAudioComponent::SetPaused hops before calling it too.
		const uint64 PausedAudioComponentID = AudioComponentID;
		FAudioThread::RunCommandOnAudioThread([AudioDevice, PausedAudioComponentID, bInIsPaused]()
		{
			AudioDevice->PauseActiveSound(PausedAudioComponentID, bInIsPaused);
		});
	}

	void FSubsonicActiveSoundInstance::SetSound(USoundBase* InSound)
	{
		// The container play describes the sound it started, so a sound set in its place takes no live update meant for that
		// one; a play sets its record after its sound.
		if (InSound != Sound)
		{
			ContainerPlay.Reset();
		}
		Sound = InSound;

		// A playing sound restarts on the new asset from the top, as UAudioComponent::SetSound stops and plays a component
		// limited to one sound. FActiveSound captures its sound when it starts, so nothing short of a restart would reach it.
		if (bIsPlaying)
		{
			Play(0.0f);
		}
	}

	void FSubsonicActiveSoundInstance::SetAttenuationSettings(USoundAttenuation* InAttenuationSettings)
	{
		AttenuationSettings = InAttenuationSettings;
		if (!HasLivePlayback())
		{
			return;
		}

		if (FAudioDevice* AudioDevice = GetAudioDevice())
		{
			// UAudioComponent::SetAttenuationSettings's body: the live sound reads the asset on every update it is attenuated for.
			AudioDevice->SendCommandToActiveSounds(AudioComponentID, [Attenuation = TObjectPtr<USoundAttenuation>(InAttenuationSettings)](FActiveSound& ActiveSound)
			{
				ActiveSound.SetAttenuationSettingsAsset(Attenuation);
			});
		}
	}

	void FSubsonicActiveSoundInstance::SetConcurrencySet(const TSet<TObjectPtr<USoundConcurrency>>& InConcurrencySet)
	{
		ConcurrencySet = InConcurrencySet;
	}

	void FSubsonicActiveSoundInstance::SetSpatialization(const bool bInAllowSpatialization, const bool bInReverb, const bool bInIsUISound)
	{
		bAllowSpatialization = bInAllowSpatialization;
		bReverb = bInReverb;
		bIsUISound = bInIsUISound;
	}

	void FSubsonicActiveSoundInstance::SetVolumeMultiplier(const float InVolumeMultiplier)
	{
		VolumeMultiplier = InVolumeMultiplier;
		if (!HasLivePlayback())
		{
			return;
		}

		if (FAudioDevice* AudioDevice = GetAudioDevice())
		{
			AudioDevice->SendCommandToActiveSounds(AudioComponentID, [InVolumeMultiplier](FActiveSound& ActiveSound)
			{
				ActiveSound.SetVolume(InVolumeMultiplier);
			});
		}
	}

	void FSubsonicActiveSoundInstance::SetPitchMultiplier(const float InPitchMultiplier)
	{
		// The window end follows the wave at the rate it played at so far, then at the new one.
		if (WindowEnd.IsSet())
		{
			ReanchorWindowEnd();
		}

		PitchMultiplier = InPitchMultiplier;
		if (WindowEnd.IsSet())
		{
			WindowEnd->PlaybackRate = GetPlaybackRate();
			ScheduleWindowEnd();
		}

		if (!HasLivePlayback())
		{
			return;
		}

		if (FAudioDevice* AudioDevice = GetAudioDevice())
		{
			AudioDevice->SendCommandToActiveSounds(AudioComponentID, [InPitchMultiplier](FActiveSound& ActiveSound)
			{
				ActiveSound.SetPitch(InPitchMultiplier);
			});
		}
	}

	void FSubsonicActiveSoundInstance::SetLowPassFilter(const bool bInEnabled, const float InFrequency)
	{
		bEnableLowPassFilter = bInEnabled;
		if (bInEnabled)
		{
			LowPassFilterFrequency = InFrequency;
		}

		if (!HasLivePlayback())
		{
			return;
		}

		if (FAudioDevice* AudioDevice = GetAudioDevice())
		{
			AudioDevice->SendCommandToActiveSounds(AudioComponentID, [bInEnabled, Frequency = LowPassFilterFrequency](FActiveSound& ActiveSound)
			{
				ActiveSound.bEnableLowPassFilter = bInEnabled;
				ActiveSound.LowPassFilterFrequency = Frequency;
			});
		}
	}

	void FSubsonicActiveSoundInstance::SetHighPassFilter(const bool bInEnabled, const float InFrequency)
	{
		bEnableHighPassFilter = bInEnabled;
		if (bInEnabled)
		{
			HighPassFilterFrequency = InFrequency;
		}

		if (!HasLivePlayback())
		{
			return;
		}

		if (FAudioDevice* AudioDevice = GetAudioDevice())
		{
			AudioDevice->SendCommandToActiveSounds(AudioComponentID, [bInEnabled, Frequency = HighPassFilterFrequency](FActiveSound& ActiveSound)
			{
				ActiveSound.bEnableHighPassFilter = bInEnabled;
				ActiveSound.HighPassFilterFrequency = Frequency;
			});
		}
	}

	void FSubsonicActiveSoundInstance::SetModulationRouting(const FSoundModulationDefaultRoutingSettings& InModulationRouting)
	{
		ModulationRouting = InModulationRouting;
		if (!HasLivePlayback())
		{
			return;
		}

		if (FAudioDevice* AudioDevice = GetAudioDevice())
		{
			// The modulators are kept alive by AddReferencedObjects, so the copy the command carries names live objects.
			AudioDevice->SendCommandToActiveSounds(AudioComponentID, [Routing = ModulationRouting](FActiveSound& ActiveSound)
			{
				ActiveSound.SetNewModulationRouting(Routing);
			});
		}
	}

	void FSubsonicActiveSoundInstance::SetParameters(TArray<FAudioParameter>&& InParameters)
	{
		if (HasLivePlayback())
		{
			SendParameters(TArray<FAudioParameter>(InParameters));
		}

		// Merged rather than appended, so the instance holds the latest value per name and a sound restarting after a
		// stop begins with the values authored while it was silent.
		FAudioParameter::Merge(MoveTemp(InParameters), Parameters);
	}

	void FSubsonicActiveSoundInstance::SetTriggerParameter(const FName InTriggerName)
	{
		if (InTriggerName.IsNone() || !HasLivePlayback())
		{
			return;
		}

		// One command per trigger rather than one array: a trigger is an event, and merging repeats of the same name
		// would collapse them into one firing.
		SendParameters({ FAudioParameter(InTriggerName, EAudioParameterType::Trigger) });
	}

	void FSubsonicActiveSoundInstance::ResetParameters()
	{
		Parameters.Reset();
	}

	void FSubsonicActiveSoundInstance::SendParameters(TArray<FAudioParameter>&& InParameters) const
	{
		FAudioDevice* AudioDevice = GetAudioDevice();
		if (!AudioDevice || InParameters.IsEmpty())
		{
			return;
		}

		// The sound prunes the parameters it does not declare, so a MetaSound never sees a name it has no input for.
		if (Sound)
		{
			Sound->InitParameters(InParameters, ActiveSoundInstancePrivate::ParameterFeatureName);
			if (InParameters.IsEmpty())
			{
				return;
			}
		}

		AudioDevice->SendCommandToActiveSounds(AudioComponentID, [SentParameters = MoveTemp(InParameters)](FActiveSound& ActiveSound)
		{
			if (::Audio::IParameterTransmitter* Transmitter = ActiveSound.GetTransmitter())
			{
				// Copied per active sound: the command can run for more than one and SetParameters consumes what it is given.
				TArray<FAudioParameter> ParametersForThisSound = SentParameters;
				Transmitter->SetParameters(MoveTemp(ParametersForThisSound));
			}
		});
	}

	void FSubsonicActiveSoundInstance::SyncTransform()
	{
		const USceneComponent* Source = TransformSource.Get();
		if (!Source)
		{
			return;
		}

		const FTransform SourceTransform = Source->GetComponentTransform();
		if (SourceTransform.Equals(Transform))
		{
			return;
		}

		Transform = SourceTransform;
		if (!HasLivePlayback())
		{
			return;
		}

		if (FAudioDevice* AudioDevice = GetAudioDevice())
		{
			AudioDevice->SendCommandToActiveSounds(AudioComponentID, [SourceTransform](FActiveSound& ActiveSound)
			{
				ActiveSound.bLocationDefined = true;
				ActiveSound.Transform = SourceTransform;
			});
		}
	}

	void FSubsonicActiveSoundInstance::StopIfOwnerGone()
	{
		// Stale only once set and since destroyed: a sound created with no owner or transform source has neither to lose.
		if (bIsPlaying && (Owner.IsStale() || TransformSource.IsStale()))
		{
			Stop();
		}
	}

	bool FSubsonicActiveSoundInstance::SettlePlaybackCompleted()
	{
		check(IsInGameThread());

		// An instance that never handed a sound over has no playback for this to be the last of.
		if (!HasLivePlayback())
		{
			return true;
		}

		--LivePlaybackCount;
		if (HasLivePlayback())
		{
			// The completion of a playback a restart replaced: the newer one still plays.
			return false;
		}

		// The device has already ended the sound, so this only brings the authored state back in line.
		bIsPlaying = false;
		return true;
	}

	void FSubsonicActiveSoundInstance::SetFinishedListener(const void* InOwner, FOnActiveSoundFinished::FDelegate&& Listener)
	{
		if (FDelegateHandle* ExistingHandle = FinishedListeners.Find(InOwner))
		{
			FinishedEvent.Remove(*ExistingHandle);
		}
		FinishedListeners.Add(InOwner, FinishedEvent.Add(MoveTemp(Listener)));
	}

	void FSubsonicActiveSoundInstance::AddReferencedObjects(FReferenceCollector& Collector)
	{
		Collector.AddReferencedObject(Sound);
		Collector.AddReferencedObject(AttenuationSettings);
		Collector.AddReferencedObjects(ConcurrencySet);

		// Walked by reflection, which keeps the objects inside the routing's TSets and inside each FAudioParameter
		// reachable without this having to know how either stores them.
		Collector.AddPropertyReferences(FSoundModulationDefaultRoutingSettings::StaticStruct(), &ModulationRouting);
		for (FAudioParameter& Parameter : Parameters)
		{
			Collector.AddPropertyReferences(FAudioParameter::StaticStruct(), &Parameter);
		}
	}

	FAudioDevice* FSubsonicActiveSoundInstance::GetAudioDevice() const
	{
		FAudioDeviceManager* DeviceManager = FAudioDeviceManager::Get();
		return DeviceManager ? DeviceManager->GetAudioDeviceRaw(DeviceId) : nullptr;
	}
} // namespace UE::Subsonic
