// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "Trace/DataProcessors/ChaosVDDataProcessorBase.h"

namespace Chaos::VisualDebugger
{
	struct FChaosVDParticleExtraData;
}

/**
 * Data processor that deserializes traced FChaosVDParticleExtraData payloads and stores
 * them in FChaosVDParticleExtraDataContainer inside the solver frame's custom data.
 */
class FChaosVDParticleExtraDataProcessor final : public FChaosVDDataProcessorBase
{
public:
	CHAOSVD_API explicit FChaosVDParticleExtraDataProcessor();
	CHAOSVD_API ~FChaosVDParticleExtraDataProcessor();

	CHAOSVD_API virtual bool ProcessRawData(const TArray<uint8>& InData) override;

	virtual bool ShouldAlwaysSkip() const override;

	/** Merges extra data traced again for the same particle in the same frame into the data stored first: entries of a
	 * category with the same name are appended to it, other categories are added after the existing ones. */
	CHAOSVD_API static void MergeExtraData(Chaos::VisualDebugger::FChaosVDParticleExtraData& Into, Chaos::VisualDebugger::FChaosVDParticleExtraData&& From);

private:
	void HandleSettingsChanged(UObject* InSettings);

	bool bLoadParticleExtraData = true;
	bool bLoggedOldRecording = false;
};
