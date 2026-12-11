// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Audio/Encoders/AudioEncoderLibOpus.h"
#include "Audio/Encoders/Configs/AudioEncoderConfigLibOpus.h"
#include "Audio/Encoders/Configs/AudioEncoderConfigOpus.h"
#include "Modules/ModuleManager.h"

class FOpusCodecsModule : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		FAudioEncoder::RegisterPermutationsOf<FAudioEncoderLibOpus>::With<FAudioResourceCPU>::And<FAudioEncoderConfigLibOpus, FAudioEncoderConfigOpus>(
			[](TSharedRef<FAVDevice> const&, TSharedRef<FAVInstance> const&) { return true; });
	}

	virtual bool SupportsDynamicReloading() override
	{
		return false;
	}
};

IMPLEMENT_MODULE(FOpusCodecsModule, OpusCodecs);
