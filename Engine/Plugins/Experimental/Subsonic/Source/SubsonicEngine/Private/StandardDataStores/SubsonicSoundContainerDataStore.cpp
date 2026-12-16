// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StandardDataStores/SubsonicSoundContainerDataStore.h"

#include "Engine/StreamableManager.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Sound/SoundWave.h"
#include "SubsonicCoreLog.h"
#include "SubsonicEventCollection.h"
#include "SubsonicSoundContainer.h"
#include "UObject/SoftObjectPath.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SubsonicSoundContainerDataStore)

namespace UE::Subsonic
{
	void USubsonicSoundContainerDataStore::Deinitialize()
	{
		for (TPair<Core::FExecutorScopeKey, FExecutorWaves>& Pair : ExecutorWaves)
		{
			ReleaseRequest(Pair.Value.Request);
		}
		ExecutorWaves.Empty();
		Shuffles.Empty();

		Super::Deinitialize();
	}

	void USubsonicSoundContainerDataStore::OnExecutorRegistered(const Core::FSubsonicExecutor& InExecutor)
	{
		const Core::FSubsonicEventCollectionDefinition* Collection = InExecutor.GetCollection();
		if (!Collection)
		{
			return;
		}

		TArray<FSoftObjectPath> Paths;
		SoundContainer::GatherWavesToLoadWithParent(*Collection, Paths);
		if (Paths.IsEmpty())
		{
			return;
		}

		FExecutorWaves& Waves = ExecutorWaves.FindOrAdd(Core::FExecutorScopeKey(InExecutor));
		if (Waves.Request.IsValid())
		{
			Waves.Request->ReleaseHandle();
		}
		Waves.Request = StreamableManager.RequestAsyncLoad(MoveTemp(Paths));
	}

	void USubsonicSoundContainerDataStore::OnCollectionUnregistered(const Core::FCollectionHandle& InHandle)
	{
		for (TMap<FShuffleKey, FSoundContainerShuffle>::TIterator It = Shuffles.CreateIterator(); It; ++It)
		{
			if (It.Key().Action.Event.Collection == InHandle)
			{
				It.RemoveCurrent();
			}
		}
	}

	void USubsonicSoundContainerDataStore::OnExecutorUnregistered(const Core::FSubsonicExecutor& InExecutor)
	{
		const Core::FExecutorScopeKey Key(InExecutor);
		FExecutorWaves Waves;
		if (ExecutorWaves.RemoveAndCopyValue(Key, Waves))
		{
			ReleaseRequest(Waves.Request);
		}

		for (TMap<FShuffleKey, FSoundContainerShuffle>::TIterator It = Shuffles.CreateIterator(); It; ++It)
		{
			if (It.Key().Executor == Key)
			{
				It.RemoveCurrent();
			}
		}
	}

	void USubsonicSoundContainerDataStore::ReleaseRequest(const TSharedPtr<FStreamableHandle>& Request)
	{
		if (!Request.IsValid())
		{
			return;
		}

		// A release defers while the request still loads, which would keep the waves it has loaded until the rest arrive;
		// a cancel lets them go now.
		if (Request->IsLoadingInProgress())
		{
			Request->CancelHandle();
		}
		else
		{
			Request->ReleaseHandle();
		}
	}

	void USubsonicSoundContainerDataStore::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
	{
		USubsonicSoundContainerDataStore* This = CastChecked<USubsonicSoundContainerDataStore>(InThis);
		for (TPair<Core::FExecutorScopeKey, FExecutorWaves>& Pair : This->ExecutorWaves)
		{
			Collector.AddReferencedObjects(Pair.Value.Loaded);
		}

		Super::AddReferencedObjects(InThis, Collector);
	}

	USoundWave* USubsonicSoundContainerDataStore::LoadWave(const Core::FExecutorScopeKey& InKey, const FSoundContainer& Container, int32 Index)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(USubsonicSoundContainerDataStore::LoadWave);

		if (!Container.SoundData.IsValidIndex(Index))
		{
			return nullptr;
		}

		const TSoftObjectPtr<USoundWave>& SoftWave = Container.SoundData[Index].SoundWave;
		USoundWave* Wave = SoftWave.Get();
		if (!Wave && !SoftWave.IsNull())
		{
			if (Container.LoadBehavior == ESoundContainerLoadBehavior::WithParent)
			{
				UE_LOGF(LogSubsonic, Warning,
					"Loading '%ls' as it plays: its container loads with the executor, which has not loaded it yet.",
					*SoftWave.ToString())
			}
			Wave = SoftWave.LoadSynchronous();
		}

		return Wave && UE::SoundContainer::CanHoldWave(*Wave) ? Wave : nullptr;
	}

	void USubsonicSoundContainerDataStore::KeepWave(const Core::FExecutorScopeKey& InKey, USoundWave& Wave)
	{
		ExecutorWaves.FindOrAdd(InKey).Loaded.AddUnique(&Wave);
	}

	FSoundContainerShuffle& USubsonicSoundContainerDataStore::FindOrAddShuffle(const Core::FExecutorScopeKey& InKey, const Core::FActionHandle& Action)
	{
		return Shuffles.FindOrAdd(FShuffleKey{ .Executor = InKey, .Action = Action });
	}
} // namespace UE::Subsonic
