// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Audio/AudioEncoder.h"
#include "AVExtension.h"
#include "AVUtility.h"

/**
 * libopus encoder settings. Bitrate, Samplerate and NumChannels come from FAudioEncoderConfig.
 */
struct FAudioEncoderConfigLibOpus : public FAudioEncoderConfig
{
public:
	/** Duration of each Opus packet: 2.5, 5, 10, 20, 40 or 60 ms (given in tenths of a millisecond to allow 2.5). */
	int32 FrameDurationTenthsMs = 200;
	/** 0 to 10; higher costs more CPU for better quality. */
	int32 Complexity = 10;
	/** Enables variable bitrate (VBR) encoding when true, or constrained CBR when false. */
	bool bVBR = true;

	/** Constructs a libopus encoder config with the given preset and 48 kHz default sample rate. */
	FAudioEncoderConfigLibOpus(EAVPreset Preset = EAVPreset::Default)
		: FAudioEncoderConfig(Preset)
	{
		Samplerate = 48000;
	}

	/** Returns true when all base and libopus-specific config fields match Other. */
	bool operator==(FAudioEncoderConfigLibOpus const& Other) const
	{
		return Bitrate == Other.Bitrate && Samplerate == Other.Samplerate && NumChannels == Other.NumChannels
			&& FrameDurationTenthsMs == Other.FrameDurationTenthsMs && Complexity == Other.Complexity && bVBR == Other.bVBR;
	}

	/** Returns true when any config field differs from Other. */
	bool operator!=(FAudioEncoderConfigLibOpus const& Other) const
	{
		return !(*this == Other);
	}
};

template <>
FAVResult FAVExtension::TransformConfig(FAudioEncoderConfigLibOpus& OutConfig, struct FAudioEncoderConfigOpus const& InConfig);

DECLARE_TYPEID(FAudioEncoderConfigLibOpus, OPUSCODECS_API);
