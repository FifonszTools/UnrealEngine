// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Audio/Encoders/Configs/AudioEncoderConfigWMF.h"

THIRD_PARTY_INCLUDES_START
#include "Windows/AllowWindowsPlatformTypes.h"
#include <wmcodecdsp.h>
#include "Windows/HideWindowsPlatformTypes.h"
THIRD_PARTY_INCLUDES_END

#include "Audio/Encoders/Configs/AudioEncoderConfigAAC.h"

REGISTER_TYPEID(FAudioEncoderConfigWMF);

template <>
DLLEXPORT FAVResult FAVExtension::TransformConfig(FAudioEncoderConfigWMF& OutConfig, FAudioEncoderConfigAAC const& InConfig)
{
	// The sample rate, channel count and bitrate the caller asked for, not the WMF defaults.
	static_cast<FAudioEncoderConfig&>(OutConfig) = InConfig;
	// WMF AACMFTEncoder only accepts 96, 128, 160, or 192 kbps.
	if (OutConfig.Bitrate <= 112000)
	{
		OutConfig.Bitrate = 96000;
	}
	else if (OutConfig.Bitrate <= 144000)
	{
		OutConfig.Bitrate = 128000;
	}
	else if (OutConfig.Bitrate <= 176000)
	{
		OutConfig.Bitrate = 160000;
	}
	else
	{
		OutConfig.Bitrate = 192000;
	}
	OutConfig.CodecType = __uuidof(AACMFTEncoder);

	return EAVResult::Success;
}
