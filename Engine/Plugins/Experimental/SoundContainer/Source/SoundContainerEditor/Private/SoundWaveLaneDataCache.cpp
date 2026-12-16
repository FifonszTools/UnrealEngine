// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "SoundWaveLaneDataCache.h"

#include "Editor.h"
#include "Misc/CoreDelegates.h"
#include "Sound/SoundWave.h"
#include "Subsystems/ImportSubsystem.h"
#include "UObject/UObjectGlobals.h"

namespace UE::SoundContainer::Editor
{
	namespace SoundWaveLaneDataCachePrivate
	{
		FSoundWaveLaneDataCache* Instance = nullptr;
	}

	FSoundWaveLaneDataCache::FSoundWaveLaneDataCache()
	{
		ensureMsgf(!SoundWaveLaneDataCachePrivate::Instance, TEXT("Only the editor module creates a lane data cache"));
		SoundWaveLaneDataCachePrivate::Instance = this;

		if (GEditor)
		{
			SubscribeToReimports();
		}
		else
		{
			PostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FSoundWaveLaneDataCache::SubscribeToReimports);
		}

		ObjectPropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddRaw(this, &FSoundWaveLaneDataCache::HandleObjectPropertyChanged);
	}

	FSoundWaveLaneDataCache::~FSoundWaveLaneDataCache()
	{
		if (UObjectInitialized())
		{
			if (UImportSubsystem* BoundImportSubsystem = ImportSubsystem.Get())
			{
				BoundImportSubsystem->OnAssetReimport.Remove(AssetReimportHandle);
			}
		}

		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(ObjectPropertyChangedHandle);

		if (SoundWaveLaneDataCachePrivate::Instance == this)
		{
			SoundWaveLaneDataCachePrivate::Instance = nullptr;
		}
	}

	FSoundWaveLaneDataCache* FSoundWaveLaneDataCache::Get()
	{
		return SoundWaveLaneDataCachePrivate::Instance;
	}

	TSharedPtr<const FWaveformLaneData> FSoundWaveLaneDataCache::GetOrBuild(const USoundWave& Wave)
	{
		// GetImportedSoundWaveData reads the wave's own NumChannels (a check and a modulo), so a wave without a
		// channel count is turned away before it.
		if (Wave.IsProcedurallyGenerated() || !Wave.RawData.HasPayloadData() || Wave.NumChannels <= 0)
		{
			return nullptr;
		}

		const FObjectKey Key(&Wave);
		const FIoHash CurrentPayloadId = Wave.RawData.RawData.GetPayloadId();

		if (FEntry* Existing = Entries.Find(Key))
		{
			if (Existing->PayloadId == CurrentPayloadId)
			{
				TouchRecency(Key);
				return Existing->Data;
			}

			// A reimport notification was missed. Other holders still draw the old peaks, so tell them as a reimport does.
			InvalidateWave(Wave);
		}

		TArray<uint8> InterleavedPcmBytes;
		uint32 WaveSampleRate = 0;
		uint16 WaveNumChannels = 0;
		if (!Wave.GetImportedSoundWaveData(InterleavedPcmBytes, WaveSampleRate, WaveNumChannels) || WaveNumChannels == 0)
		{
			return nullptr;
		}

		TConstArrayView<int16> InterleavedPcm(reinterpret_cast<const int16*>(InterleavedPcmBytes.GetData()), InterleavedPcmBytes.Num() / sizeof(int16));
		TSharedRef<FWaveformLaneData> BuiltData = BuildWaveformLaneData(InterleavedPcm, WaveNumChannels, WaveSampleRate);

		Entries.Add(Key, FEntry{ BuiltData, CurrentPayloadId });
		TouchRecency(Key);

		if (RecencyOrder.Num() > MaxEntries)
		{
			// A copy, since RemoveEntry removes the key from RecencyOrder, which cannot take a reference into itself.
			const FObjectKey LeastRecentlyUsedKey = RecencyOrder[0];
			RemoveEntry(LeastRecentlyUsedKey);
		}

		return BuiltData;
	}

	void FSoundWaveLaneDataCache::HandleAssetReimport(UObject* Object)
	{
		if (const USoundWave* Wave = Cast<USoundWave>(Object))
		{
			InvalidateWave(*Wave);
		}
	}

	void FSoundWaveLaneDataCache::HandleObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event)
	{
		const USoundWave* Wave = Cast<USoundWave>(Object);
		if (!Wave)
		{
			return;
		}

		// Decoded peaks depend only on the imported payload, so rebuilding for any other property would be a full
		// decode for the same data.
		const FEntry* Existing = Entries.Find(FObjectKey(Wave));
		if (Existing && Existing->PayloadId != Wave->RawData.RawData.GetPayloadId())
		{
			InvalidateWave(*Wave);
		}
	}

	void FSoundWaveLaneDataCache::Invalidate(const USoundWave& Wave)
	{
		InvalidateWave(Wave);
	}

	FOnSoundWaveLaneDataInvalidated& FSoundWaveLaneDataCache::OnInvalidated()
	{
		return OnInvalidatedDelegate;
	}

	void FSoundWaveLaneDataCache::InvalidateWave(const USoundWave& Wave)
	{
		RemoveEntry(FObjectKey(&Wave));
		OnInvalidatedDelegate.Broadcast(Wave);
	}

	void FSoundWaveLaneDataCache::RemoveEntry(const FObjectKey& Key)
	{
		Entries.Remove(Key);
		RecencyOrder.Remove(Key);
	}

	void FSoundWaveLaneDataCache::SubscribeToReimports()
	{
		FCoreDelegates::GetOnPostEngineInit().Remove(PostEngineInitHandle);
		PostEngineInitHandle.Reset();

		if (UImportSubsystem* BoundImportSubsystem = GEditor ? GEditor->GetEditorSubsystem<UImportSubsystem>() : nullptr)
		{
			ImportSubsystem = BoundImportSubsystem;
			AssetReimportHandle = BoundImportSubsystem->OnAssetReimport.AddRaw(this, &FSoundWaveLaneDataCache::HandleAssetReimport);
		}
	}

	void FSoundWaveLaneDataCache::TouchRecency(const FObjectKey& Key)
	{
		RecencyOrder.Remove(Key);
		RecencyOrder.Add(Key);
	}
} // namespace UE::SoundContainer::Editor
