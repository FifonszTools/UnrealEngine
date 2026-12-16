// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Delegates/Delegate.h"
#include "Delegates/IDelegateInstance.h"
#include "IO/IoHash.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "WaveformLaneData.h"

#define UE_API SOUNDCONTAINEREDITOR_API

class USoundWave;
class UImportSubsystem;
class UObject;
struct FPropertyChangedEvent;

namespace UE::SoundContainer::Editor
{
	// Process-wide cache of decoded waveform peaks, keyed by sound wave identity and validated
	// against the imported payload hash so a missed reimport notification self-heals on next lookup. Data
	// already handed out does not change, so a holder listens to OnInvalidated and builds again.
	// Created and torn down once by FModule::StartupModule / ShutdownModule.
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnSoundWaveLaneDataInvalidated, const USoundWave& /* Wave */);

	class UE_INTERNAL FSoundWaveLaneDataCache
	{
	public:
		UE_NONCOPYABLE(FSoundWaveLaneDataCache)

		FSoundWaveLaneDataCache();
		~FSoundWaveLaneDataCache();

		// The module's instance; null outside the editor module's lifetime.
		UE_API static FSoundWaveLaneDataCache* Get();

		// Null for a procedural wave, one with no payload data or no channel count, or one the import cannot read;
		// never built from paint or tick.
		UE_API TSharedPtr<const FWaveformLaneData> GetOrBuild(const USoundWave& Wave);

		UE_API void Invalidate(const USoundWave& Wave);

		// Broadcast when a wave's entry is dropped for a reimport or Invalidate, whether or not one was cached, since
		// data handed out earlier may still be drawn, when a property change leaves a cached wave with a different
		// imported payload, and when GetOrBuild finds a cached entry whose payload changed. Other property changes
		// (volume, pitch, a slider mid-drag) do not fire it.
		UE_API FOnSoundWaveLaneDataInvalidated& OnInvalidated();

	private:
		struct FEntry
		{
			TSharedRef<const FWaveformLaneData> Data;
			FIoHash PayloadId;
		};

		void HandleAssetReimport(UObject* Object);
		void HandleObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event);
		void InvalidateWave(const USoundWave& Wave);
		void RemoveEntry(const FObjectKey& Key);

		// The import subsystem belongs to GEditor, which the module's startup can precede.
		void SubscribeToReimports();

		void TouchRecency(const FObjectKey& Key);

		static constexpr int32 MaxEntries = 64;

		TMap<FObjectKey, FEntry> Entries;
		TArray<FObjectKey> RecencyOrder; // front = least recently used
		FDelegateHandle AssetReimportHandle;
		TWeakObjectPtr<UImportSubsystem> ImportSubsystem; // the subsystem AssetReimportHandle is bound on
		FDelegateHandle ObjectPropertyChangedHandle;
		FOnSoundWaveLaneDataInvalidated OnInvalidatedDelegate;
		FDelegateHandle PostEngineInitHandle;
	};
} // namespace UE::SoundContainer::Editor

#undef UE_API
