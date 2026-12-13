// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "MediaToolsetVideo/VideoFrameReader.h"
#include "Templates/UniquePtr.h"

#if WITH_DEV_AUTOMATION_TESTS
#include "Templates/Function.h"
#endif

/**
 * Video readers that launch the ffmpeg and ffprobe programs rather than linking a media framework, so a machine
 * needs only ffmpeg on its PATH, or at r.MediaToolsetVideo.FfmpegPath. Available wherever processes can be
 * launched, Windows included.
 */
namespace UE::MediaToolsetVideo
{
	/** Whether ffmpeg and ffprobe can both be launched. OutError names what is missing. */
	[[nodiscard]] MEDIATOOLSETVIDEO_API bool IsFfmpegReaderAvailable(FString& OutError);

	/** An ffmpeg-process reader, or nullptr on a platform that cannot launch processes. */
	[[nodiscard]] MEDIATOOLSETVIDEO_API TUniquePtr<IVideoFrameReader> CreateFfmpegVideoFrameReader();

#if WITH_DEV_AUTOMATION_TESTS
	/** A reader that reports each ffmpeg process it starts, so a test can check that process afterwards. */
	[[nodiscard]] TUniquePtr<IVideoFrameReader> CreateFfmpegVideoFrameReaderForTesting(TFunction<void(uint32 ProcessId)> OnProcessLaunched);
#endif
}
