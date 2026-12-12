// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"

namespace UE::RealtimeRecorder::H264
{
	/** One access unit converted from Annex B to the length-prefixed form an MP4 sample needs. */
	struct FAccessUnit
	{
		/** NAL units with 4-byte big-endian length prefixes; parameter sets and access unit delimiters are removed. */
		TArray<uint8> Sample;

		/** The last SPS and PPS seen in the access unit, without start codes; empty when the access unit had none. */
		TArray<uint8> Sps;
		TArray<uint8> Pps;

		bool bHasIdrSlice = false;
	};

	/** Splits an Annex B access unit into a 4-byte length-prefixed MP4 sample plus any parameter sets. */
	[[nodiscard]] FAccessUnit ConvertAnnexBToSample(TConstArrayView64<uint8> AnnexB);

	/**
	 * Builds an AVCDecoderConfigurationRecord (the payload of an `avcC` box, ISO/IEC 14496-15 5.3.3.1) with
	 * 4-byte NAL lengths. Returns an empty array when the SPS is too short to read the profile and level from.
	 */
	[[nodiscard]] TArray<uint8> MakeAvcDecoderConfigurationRecord(TConstArrayView<uint8> Sps, TConstArrayView<uint8> Pps);
}
