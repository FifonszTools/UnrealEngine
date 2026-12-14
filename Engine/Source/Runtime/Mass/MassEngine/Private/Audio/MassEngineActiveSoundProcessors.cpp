// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Audio/MassEngineActiveSoundProcessors.h"

#include "Audio/MassActiveSoundHandle.h"
#include "Audio/MassActiveSoundStateFragment.h"
#include "Audio/MassEngineActiveSoundFragments.h"
#include "AudioDevice.h"
#include "Engine/World.h"
#include "Mass/CommandBuffer.h"
#include "Mass/EntityFragments.h"
#include "Mass/ExecutionContext.h"
#include "MassEndOfFrameSubsystem.h"
#include "MassEngineRenderPoseUtils.h"
#include "MassEngineTypes.h"
#include "MassSignalSubsystem.h"
#include "Mesh/MassEngineMeshUtils.h"
#include "Misc/App.h"
#include "Sound/SoundBase.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MassEngineActiveSoundProcessors)

namespace UE::MassEngine::ActiveSound::Private
{
	/**
	 * The audio device this pass plays on, or null when nothing should sound.
	 * FApp::CanEverRenderAudio covers dedicated servers and commandlets, which do have a device but must not start sounds on it.
	 */
	FAudioDevice* GetActiveAudioDevice(const FMassEntityManager& EntityManager)
	{
		return FApp::CanEverRenderAudio() ? UE::MassEngine::ActiveSound::GetAudioDevice(EntityManager) : nullptr;
	}

	/**
	 * Drives the entity's sound from AppliedPlayState to the state AudioFragment asks for, and reports the state actually reached.
	 * Only the transitions are issued: a signal that changed a parameter or the transform must not restart a playing sound.
	 * A play naming an epoch the entity has not played yet is a transition of its own, even from Playing.
	 */
	EMassActiveSoundPlayState ApplyPlayState(FAudioDevice& AudioDevice, UWorld* World, FMassActiveSoundStateFragment& StateFragment, const FTransform& Transform
		, const FMassActiveSoundFragment& AudioFragment, const FMassActiveSoundAssetsFragment* AssetsFragment, const FMassActiveSoundParametersFragment* ParametersFragment)
	{
		const EMassActiveSoundPlayState Desired = AudioFragment.PlayState;
		const bool bIsNewPlay = Desired == EMassActiveSoundPlayState::Playing && AudioFragment.PlayEpoch != StateFragment.AppliedPlayEpoch;
		if (Desired == StateFragment.AppliedPlayState && !bIsNewPlay)
		{
			return Desired;
		}

		// Recorded before the outcome: a play that could not start has still been acted on, and must not be taken for a new one on the next signal.
		StateFragment.AppliedPlayEpoch = AudioFragment.PlayEpoch;

		if (Desired == EMassActiveSoundPlayState::Stopped)
		{
			StateFragment.Sound.Stop(AudioDevice);
			return EMassActiveSoundPlayState::Stopped;
		}

		// A new play restarts a sound the device may still be playing, as UAudioComponent::PlayInternal stops an active component that cannot play multiple instances.
		if (StateFragment.AppliedPlayState != EMassActiveSoundPlayState::Stopped)
		{
			StateFragment.Sound.Stop(AudioDevice);
		}

		if (!AssetsFragment)
		{
			return EMassActiveSoundPlayState::Stopped;
		}

		// The parameters travel with the start rather than through a later command, so the sound is audible with its current values from its first buffer.
		TArray<FAudioParameter> Parameters = ParametersFragment ? ParametersFragment->Parameters : TArray<FAudioParameter>();
		if (!StateFragment.Sound.Start(AudioDevice, World, Transform, AudioFragment, *AssetsFragment, MoveTemp(Parameters)))
		{
			return EMassActiveSoundPlayState::Stopped;
		}
		return Desired;
	}

	/**
	 * Fires the entity's queued triggers on its sound when its applied play state is not Stopped, and empties the queue either way.
	 * A stopped sound drops them, as ISoundParameterControllerInterface::SetTriggerParameter drops one.
	 */
	void DrainPendingTriggers(FAudioDevice& AudioDevice, const FMassActiveSoundStateFragment& StateFragment, const FMassActiveSoundAssetsFragment* AssetsFragment
		, FMassActiveSoundParametersFragment& ParametersFragment)
	{
		if (StateFragment.AppliedPlayState != EMassActiveSoundPlayState::Stopped)
		{
			USoundBase* Sound = AssetsFragment ? AssetsFragment->Sound.Get() : nullptr;
			StateFragment.Sound.FireTriggers(AudioDevice, Sound, ParametersFragment.PendingTriggers);
		}
		ParametersFragment.PendingTriggers.Reset();
	}
}

//----------------------------------------------------------------------//
// UMassActiveSoundCreateProcessor
//----------------------------------------------------------------------//
UMassActiveSoundCreateProcessor::UMassActiveSoundCreateProcessor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, EntityQuery(*this)
{
	// Nothing here touches the audio device: the pass only stages a composition change, which the command buffer applies at flush time.
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	// The Apply stage of the Mass end-of-frame pass, with the render-state consumers of the same signals: a paused or TimeOnly world then drains the sound signals too.
	SetProcessingPhaseName(UE::MassEngine::EndOfFrameStageNames::Apply);
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::CreateRenderState;
	// Matches the light path: the update group runs first, so a change published in the same frame as the creation is already in the fragments the first start reads.
	ExecutionOrder.ExecuteAfter.Add(UE::Mass::ProcessorGroupNames::UpdateRenderState);
}

void UMassActiveSoundCreateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddRequirement<FMassActiveSoundFragment>(EMassFragmentAccess::None);
	EntityQuery.AddRequirement<FTransformFragment>(EMassFragmentAccess::None);
	EntityQuery.AddTagRequirement<FMassActiveSoundCreatedTag>(EMassFragmentPresence::None);
}

void UMassActiveSoundCreateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[](FMassExecutionContext& Context)
		{
			// One batched composition change for the whole chunk, and the same one whatever the world has for an audio device:
			// the playback state is what carries the id a stop is issued on, so it must be on the entity before anything starts a sound under it.
			// The start pass, which runs once both are there, is what turns the pending tag into a playing sound.
			Context.Defer().AddElements<FMassActiveSoundStateFragment, FMassActiveSoundCreatedTag, FMassActiveSoundStartPendingTag>(Context.GetEntities());
		});
}

//----------------------------------------------------------------------//
// UMassActiveSoundStartProcessor
//----------------------------------------------------------------------//
UMassActiveSoundStartProcessor::UMassActiveSoundStartProcessor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
	, EntityQuery(*this)
{
	// FAudioDevice::AddNewActiveSound and the id-keyed commands hop to the audio thread themselves, but they must be called from the game thread.
	bRequiresGameThreadExecution = true;
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	// The Apply stage of the Mass end-of-frame pass, with the create pass (see UMassActiveSoundCreateProcessor).
	SetProcessingPhaseName(UE::MassEngine::EndOfFrameStageNames::Apply);
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::UpdateRenderState;
	// Pinned ahead of the signal pass so a play signalled in the frame of the first start lands on a started sound.
	ExecutionOrder.ExecuteBefore.Add(UMassActiveSoundUpdateProcessor::StaticClass()->GetFName());
}

void UMassActiveSoundStartProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddRequirement<FMassActiveSoundStateFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassActiveSoundFragment>(EMassFragmentAccess::ReadOnly);
	UE::MassEngine::RenderPose::AddRequirements(EntityQuery);
	EntityQuery.AddRequirement<FMassActiveSoundParametersFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddConstSharedRequirement<FMassActiveSoundAssetsFragment>(EMassFragmentPresence::Optional);
	EntityQuery.AddTagRequirement<FMassActiveSoundStartPendingTag>(EMassFragmentPresence::All);
}

void UMassActiveSoundStartProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	FAudioDevice* AudioDevice = UE::MassEngine::ActiveSound::Private::GetActiveAudioDevice(EntityManager);
	UWorld* World = EntityManager.GetWorld();

	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[AudioDevice, World](FMassExecutionContext& Context)
		{
			if (AudioDevice)
			{
				const TArrayView<FMassActiveSoundStateFragment> StateFragments = Context.GetMutableFragmentView<FMassActiveSoundStateFragment>();
				const TConstArrayView<FMassActiveSoundFragment> AudioFragments = Context.GetFragmentView<FMassActiveSoundFragment>();
				const UE::MassEngine::RenderPose::FChunkView RenderPoseView(Context);
				const TArrayView<FMassActiveSoundParametersFragment> ParametersFragments = Context.GetMutableFragmentView<FMassActiveSoundParametersFragment>();
				const FMassActiveSoundAssetsFragment* AssetsFragment = Context.GetConstSharedFragmentPtr<FMassActiveSoundAssetsFragment>();

				for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
				{
					FMassActiveSoundStateFragment& StateFragment = StateFragments[*EntityIt];
					FMassActiveSoundParametersFragment* ParametersFragment = ParametersFragments.IsEmpty() ? nullptr : &ParametersFragments[*EntityIt];

					const FTransform Transform = RenderPoseView.GetRenderTransform(*EntityIt);
					StateFragment.AppliedPlayState = UE::MassEngine::ActiveSound::Private::ApplyPlayState(*AudioDevice, World, StateFragment, Transform
						, AudioFragments[*EntityIt], AssetsFragment, ParametersFragment);
					StateFragment.AppliedTransform = Transform;

					// The publisher empties the queue on every playback transition, so what is queued was fired after the last one.
					if (ParametersFragment)
					{
						UE::MassEngine::ActiveSound::Private::DrainPendingTriggers(*AudioDevice, StateFragment, AssetsFragment, *ParametersFragment);
					}
				}
			}

			// Consumed either way: an entity in a world with no audio device stays Stopped and retries whenever a playback signal reaches the update pass.
			Context.Defer().RemoveTag<FMassActiveSoundStartPendingTag>(Context.GetEntities());
		});
}

//----------------------------------------------------------------------//
// UMassActiveSoundUpdateProcessor
//----------------------------------------------------------------------//
UMassActiveSoundUpdateProcessor::UMassActiveSoundUpdateProcessor(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bRequiresGameThreadExecution = true;
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	// The Apply stage of the Mass end-of-frame pass, with the create pass (see UMassActiveSoundCreateProcessor).
	SetProcessingPhaseName(UE::MassEngine::EndOfFrameStageNames::Apply);
	ExecutionOrder.ExecuteInGroup = UE::Mass::ProcessorGroupNames::UpdateRenderState;
}

void UMassActiveSoundUpdateProcessor::InitializeInternal(UObject& Owner, const TSharedRef<FMassEntityManager>& EntityManager)
{
	Super::InitializeInternal(Owner, EntityManager);

	if (const UWorld* World = GetWorld())
	{
		if (UMassSignalSubsystem* SignalSubsystem = World->GetSubsystem<UMassSignalSubsystem>())
		{
			for (const FName RenderPoseSignal : UE::MassEngine::RenderPose::GetSignals())
			{
				SubscribeToSignal(*SignalSubsystem, RenderPoseSignal);
			}
			SubscribeToSignal(*SignalSubsystem, UE::Mass::Signals::ActiveSoundPlaybackChanged);
			SubscribeToSignal(*SignalSubsystem, UE::Mass::Signals::ActiveSoundParametersChanged);
		}
	}
}

void UMassActiveSoundUpdateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddRequirement<FMassActiveSoundStateFragment>(EMassFragmentAccess::ReadWrite);
	EntityQuery.AddRequirement<FMassActiveSoundFragment>(EMassFragmentAccess::ReadOnly);
	UE::MassEngine::RenderPose::AddRequirements(EntityQuery);
	EntityQuery.AddRequirement<FMassActiveSoundParametersFragment>(EMassFragmentAccess::ReadWrite, EMassFragmentPresence::Optional);
	EntityQuery.AddConstSharedRequirement<FMassActiveSoundAssetsFragment>(EMassFragmentPresence::Optional);
}

void UMassActiveSoundUpdateProcessor::SignalEntities(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext, FMassSignalNameLookup& EntitySignals)
{
	FAudioDevice* AudioDevice = UE::MassEngine::ActiveSound::Private::GetActiveAudioDevice(EntityManager);
	if (!AudioDevice)
	{
		// Without a device nothing drains the trigger queue, so the firings this signal carried are dropped.
		// The values stay, as they do below for a stopped entity.
		EntityQuery.ForEachEntityChunk(ExecutionContext,
			[](FMassExecutionContext& Context)
			{
				for (FMassActiveSoundParametersFragment& ParametersFragment : Context.GetMutableFragmentView<FMassActiveSoundParametersFragment>())
				{
					ParametersFragment.PendingTriggers.Reset();
				}
			});
		return;
	}
	UWorld* World = EntityManager.GetWorld();

	TArray<FName> SignalsForEntity;
	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[&EntitySignals, &SignalsForEntity, AudioDevice, World](FMassExecutionContext& Context)
		{
			const TArrayView<FMassActiveSoundStateFragment> StateFragments = Context.GetMutableFragmentView<FMassActiveSoundStateFragment>();
			const TConstArrayView<FMassActiveSoundFragment> AudioFragments = Context.GetFragmentView<FMassActiveSoundFragment>();
			const UE::MassEngine::RenderPose::FChunkView RenderPoseView(Context);
			const TArrayView<FMassActiveSoundParametersFragment> ParametersFragments = Context.GetMutableFragmentView<FMassActiveSoundParametersFragment>();
			const FMassActiveSoundAssetsFragment* AssetsFragment = Context.GetConstSharedFragmentPtr<FMassActiveSoundAssetsFragment>();

			for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
			{
				SignalsForEntity.Reset();
				EntitySignals.GetSignalsForEntity(Context.GetEntity(*EntityIt), SignalsForEntity);

				FMassActiveSoundStateFragment& StateFragment = StateFragments[*EntityIt];
				const FMassActiveSoundFragment& AudioFragment = AudioFragments[*EntityIt];
				const FTransform Transform = RenderPoseView.GetRenderTransform(*EntityIt);
				FMassActiveSoundParametersFragment* ParametersFragment = ParametersFragments.IsEmpty() ? nullptr : &ParametersFragments[*EntityIt];

				if (SignalsForEntity.Contains(UE::Mass::Signals::ActiveSoundPlaybackChanged))
				{
					const EMassActiveSoundPlayState PlayStateBefore = StateFragment.AppliedPlayState;
					const uint32 PlayEpochBefore = StateFragment.AppliedPlayEpoch;
					StateFragment.AppliedPlayState = UE::MassEngine::ActiveSound::Private::ApplyPlayState(*AudioDevice, World, StateFragment, Transform, AudioFragment
						, AssetsFragment, ParametersFragment);

					// A start, first or restart, already carried the current parameter values, so they are not set again below.
					// The publisher empties the queue on every playback transition, so what is queued was fired after the last one.
					const bool bStarted = StateFragment.AppliedPlayState != EMassActiveSoundPlayState::Stopped
						&& (PlayStateBefore == EMassActiveSoundPlayState::Stopped || PlayEpochBefore != StateFragment.AppliedPlayEpoch);
					if (bStarted)
					{
						StateFragment.AppliedTransform = Transform;
						if (ParametersFragment)
						{
							UE::MassEngine::ActiveSound::Private::DrainPendingTriggers(*AudioDevice, StateFragment, AssetsFragment, *ParametersFragment);
						}
						continue;
					}

					StateFragment.Sound.ApplyPlaybackSettings(*AudioDevice, AudioFragment, AssetsFragment);
				}

				if (ParametersFragment && SignalsForEntity.Contains(UE::Mass::Signals::ActiveSoundParametersChanged))
				{
					if (StateFragment.AppliedPlayState != EMassActiveSoundPlayState::Stopped)
					{
						USoundBase* Sound = AssetsFragment ? AssetsFragment->Sound.Get() : nullptr;
						StateFragment.Sound.SetParameters(*AudioDevice, Sound, ParametersFragment->Parameters);
					}

					// A stopped entity keeps its parameter values in the fragment, which reach the next sound it starts.
					UE::MassEngine::ActiveSound::Private::DrainPendingTriggers(*AudioDevice, StateFragment, AssetsFragment, *ParametersFragment);
				}

				// A render pose signal does not always move the entity: a change of a mesh's render transform override raises one too.
				const bool bMoved = UE::MassEngine::RenderPose::CountSignals(SignalsForEntity) > 0 && !StateFragment.AppliedTransform.Equals(Transform, 0.0);
				if (StateFragment.AppliedPlayState != EMassActiveSoundPlayState::Stopped && bMoved)
				{
					StateFragment.Sound.SetTransform(*AudioDevice, Transform);
					StateFragment.AppliedTransform = Transform;
				}
			}
		});
}

//----------------------------------------------------------------------//
// UMassActiveSoundStopProcessor
//----------------------------------------------------------------------//
UMassActiveSoundStopProcessor::UMassActiveSoundStopProcessor()
	: EntityQuery(*this)
{
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	ObservedTypes.Add(FMassActiveSoundStateFragment::StaticStruct());
	ObservedOperations = EMassObservedOperationFlags::Remove;
	bRequiresGameThreadExecution = true;
}

void UMassActiveSoundStopProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddRequirement<FMassActiveSoundStateFragment>(EMassFragmentAccess::ReadOnly);
}

void UMassActiveSoundStopProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	// The device gate is deliberately not FApp::CanEverRenderAudio here.
	// A stop must reach the device whatever the process renders, and stopping an id that never started is a no-op.
	FAudioDevice* AudioDevice = UE::MassEngine::ActiveSound::GetAudioDevice(EntityManager);
	const bool bEntityDestroyed = UE::MassEngine::Mesh::IsDestroyEntityPass(ExecutionContext);

	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[AudioDevice, bEntityDestroyed](FMassExecutionContext& Context)
		{
			if (AudioDevice)
			{
				const TConstArrayView<FMassActiveSoundStateFragment> StateFragments = Context.GetFragmentView<FMassActiveSoundStateFragment>();
				for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
				{
					StateFragments[*EntityIt].Sound.Stop(*AudioDevice);
				}
			}

			// The pending tag goes with the created one: an entity whose playback state is gone has nothing left for the start pass to apply it to.
			if (!bEntityDestroyed)
			{
				Context.Defer().RemoveElements<FMassActiveSoundCreatedTag, FMassActiveSoundStartPendingTag>(Context.GetEntities());
			}
		});
}

//----------------------------------------------------------------------//
// UMassActiveSoundDestroyStateProcessor
//----------------------------------------------------------------------//
UMassActiveSoundDestroyStateProcessor::UMassActiveSoundDestroyStateProcessor()
	: EntityQuery(*this)
{
	ExecutionFlags = static_cast<int32>(EProcessorExecutionFlags::AllWorldModes);
	// Not FTransformFragment: SceneGraph entities all carry one, and observing it would dispatch this observer for every destroyed entity in the world.
	ObservedTypes.Add(FMassActiveSoundFragment::StaticStruct());
	ObservedOperations = EMassObservedOperationFlags::Remove;
}

void UMassActiveSoundDestroyStateProcessor::ConfigureQueries(const TSharedRef<FMassEntityManager>& EntityManager)
{
	EntityQuery.AddRequirement<FMassActiveSoundStateFragment>(EMassFragmentAccess::None);
}

void UMassActiveSoundDestroyStateProcessor::Execute(FMassEntityManager& EntityManager, FMassExecutionContext& ExecutionContext)
{
	// On the destroy path UMassActiveSoundStopProcessor already runs with the full composition.
	if (UE::MassEngine::Mesh::IsDestroyEntityPass(ExecutionContext))
	{
		return;
	}

	EntityQuery.ForEachEntityChunk(ExecutionContext,
		[](FMassExecutionContext& Context)
		{
			for (FMassExecutionContext::FEntityIterator EntityIt = Context.CreateEntityIterator(); EntityIt; ++EntityIt)
			{
				Context.Defer().PushCommand<FMassCommandRemoveFragments<FMassActiveSoundStateFragment>>(Context.GetEntity(*EntityIt));
			}
		});
}
