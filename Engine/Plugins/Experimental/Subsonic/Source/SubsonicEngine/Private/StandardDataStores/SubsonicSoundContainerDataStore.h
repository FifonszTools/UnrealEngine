// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Engine/StreamableManager.h"
#include "StandardDataStores/SubsonicDataStoreBase.h"
#include "SubsonicExecutor.h"
#include "SubsonicHandles.h"
#include "SubsonicSoundContainer.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectPtr.h"

#include "SubsonicSoundContainerDataStore.generated.h"

class USoundWave;
struct FStreamableHandle;

namespace UE::Subsonic
{
	/**
	 * Loads the waves of sound containers (see SubsonicSoundContainer.h) for the executors that play them, and keeps them
	 * loaded while those executors are registered.
	 *
	 * As an executor registers, the data store requests, without waiting, every wave of each WithParent container in
	 * its collection's effective, enabled actions, and each MetaSound such an action holds as a soft reference in a
	 * container's place, as Play Sound does; SoundContainer::GatherWavesToLoadWithParent finds them by reflection, so any
	 * action holding a container is covered. LoadWave gives a play its pick, loading it then if no request has, and
	 * KeepWave keeps what a play plays with the executor: a container's pick, or a MetaSound Source in a container's
	 * place. Both let go of the waves as the executor unregisters. A playing wave decodes through its own proxy, so
	 * letting go never cuts a sound that is still playing.
	 *
	 * It also keeps where each action's Shuffle stands, per executor (FindOrAddShuffle), for every action that picks from a
	 * container, until that executor or the action's collection unregisters.
	 */
	UCLASS()
	class USubsonicSoundContainerDataStore final : public USubsonicDataStoreBase
	{
		GENERATED_BODY()

	public:
		//~ Begin USubsystem interface
		virtual void Deinitialize() override;
		//~ End USubsystem interface

		virtual void OnCollectionUnregistered(const Core::FCollectionHandle& InHandle) override;
		virtual void OnExecutorRegistered(const Core::FSubsonicExecutor& InExecutor) override;
		virtual void OnExecutorUnregistered(const Core::FSubsonicExecutor& InExecutor) override;

		static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

		// The wave of Container's entry at Index, loaded if it is not yet. A WithParent container's wave loads here only
		// if its request has not finished, or it was added after the executor registered, which warns. Null if the entry
		// names no wave, the load fails, or the wave is one the container doesn't hold, as a binding can supply (see
		// UE::SoundContainer::CanHoldWave). Only the pick that plays is kept (see KeepWave), so one set aside unplayed stays
		// loaded only while something else holds it.
		UE_INTERNAL USoundWave* LoadWave(const Core::FExecutorScopeKey& InKey, const FSoundContainer& Container, int32 Index);

		// Keeps Wave, a play's pick or MetaSound Source, loaded while the executor InKey is registered.
		UE_INTERNAL void KeepWave(const Core::FExecutorScopeKey& InKey, USoundWave& Wave);

		// Where Action's Shuffle stands within the executor InKey.
		UE_INTERNAL FSoundContainerShuffle& FindOrAddShuffle(const Core::FExecutorScopeKey& InKey, const Core::FActionHandle& Action);

	private:
		// Lets go of a preload request: cancelled while it still loads, released once it has.
		static void ReleaseRequest(const TSharedPtr<FStreamableHandle>& Request);

		struct FExecutorWaves
		{
			// The request made as the executor registered; null when it had no WithParent wave.
			TSharedPtr<FStreamableHandle> Request;

			// The picks the executor's plays played (see KeepWave).
			TArray<TObjectPtr<USoundWave>> Loaded;
		};

		FStreamableManager StreamableManager;
		TMap<Core::FExecutorScopeKey, FExecutorWaves> ExecutorWaves;

		struct FShuffleKey
		{
			Core::FExecutorScopeKey Executor;
			Core::FActionHandle Action;

			friend uint32 GetTypeHash(const FShuffleKey& Key)
			{
				return HashCombineFast(GetTypeHash(Key.Executor), GetTypeHash(Key.Action));
			}

			friend bool operator==(const FShuffleKey& A, const FShuffleKey& B)
			{
				return A.Executor == B.Executor && A.Action == B.Action;
			}
		};

		TMap<FShuffleKey, FSoundContainerShuffle> Shuffles;
	};
} // namespace UE::Subsonic
