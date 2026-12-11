// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Audio/Encoders/Configs/AudioEncoderConfigLibOpus.h"

#include "Audio/Encoders/Configs/AudioEncoderConfigOpus.h"

REGISTER_TYPEID(FAudioEncoderConfigLibOpus);

template <>
DLLEXPORT FAVResult FAVExtension::TransformConfig(FAudioEncoderConfigLibOpus& OutConfig, FAudioEncoderConfigOpus const& InConfig)
{
	static_cast<FAudioEncoderConfig&>(OutConfig) = InConfig;
	return EAVResult::Success;
}
