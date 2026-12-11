// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Audio/AudioEncoder.h"

/**
 * Configuration settings for Opus encoders. Opus runs at 8, 12, 16, 24 or 48 kHz; the encoder rejects other rates.
 */
struct FAudioEncoderConfigOpus : public FAudioEncoderConfig
{
public:
	/** Constructs an Opus encoder config with the given preset and 48 kHz default sample rate. */
	FAudioEncoderConfigOpus(EAVPreset Preset = EAVPreset::Default)
		: FAudioEncoderConfig(Preset)
	{
		Samplerate = 48000;
	}
};

DECLARE_TYPEID(FAudioEncoderConfigOpus, AVCODECSCORE_API);
