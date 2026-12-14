// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VideoBackendSelection.h"

#include "HAL/IConsoleManager.h"
#include "MediaToolsetVideo/FfmpegVideoBackends.h"
#include "StringCVarSnapshot.h"

/** Read through this, since readers are created on worker threads. */
static UE::MediaToolsetVideo::FStringCVarSnapshot VideoBackendSetting(TEXT("auto"));

static TAutoConsoleVariable<FString> CVarMediaToolsetVideoBackend(
	TEXT("r.MediaToolsetVideo.Backend"),
	TEXT("auto"),
	TEXT("Video reader backend: auto, mediafoundation or ffmpeg. Auto uses Media Foundation on Win64 and ffmpeg elsewhere."),
	FConsoleVariableDelegate::CreateLambda([](IConsoleVariable* Variable)
	{
		VideoBackendSetting.Refresh(*Variable);
	}));

static const bool bVideoBackendSettingRead = (VideoBackendSetting.Refresh(*CVarMediaToolsetVideoBackend.AsVariable()), true);

namespace UE::MediaToolsetVideo
{
const TCHAR* LexToString(EVideoBackend Backend)
{
	switch (Backend)
	{
	case EVideoBackend::MediaFoundation:
		return TEXT("mediafoundation");
	case EVideoBackend::Ffmpeg:
		return TEXT("ffmpeg");
	default:
		return TEXT("unknown");
	}
}

bool GetSelectedVideoBackend(EVideoBackend& OutBackend, FString& OutError)
{
	const FString Value = VideoBackendSetting.Get().TrimStartAndEnd();
	if (Value.IsEmpty() || Value.Equals(TEXT("auto"), ESearchCase::IgnoreCase))
	{
		OutBackend = MEDIATOOLSET_WITH_MEDIA_FOUNDATION ? EVideoBackend::MediaFoundation : EVideoBackend::Ffmpeg;
		return true;
	}
	if (Value.Equals(TEXT("mediafoundation"), ESearchCase::IgnoreCase))
	{
		OutBackend = EVideoBackend::MediaFoundation;
		return true;
	}
	if (Value.Equals(TEXT("ffmpeg"), ESearchCase::IgnoreCase))
	{
		OutBackend = EVideoBackend::Ffmpeg;
		return true;
	}
	OutError = FString::Printf(TEXT("r.MediaToolsetVideo.Backend is '%s', which is not a video backend; it accepts auto, mediafoundation or ffmpeg."), *Value);
	return false;
}

bool IVideoFrameReader::IsAvailable(FString& OutError)
{
	EVideoBackend Backend;
	if (!GetSelectedVideoBackend(Backend, OutError))
	{
		return false;
	}
	if (Backend == EVideoBackend::Ffmpeg)
	{
		return IsFfmpegReaderAvailable(OutError);
	}
#if MEDIATOOLSET_WITH_MEDIA_FOUNDATION
	return IsMediaFoundationInstalled(OutError);
#else
	OutError = TEXT("Media Foundation is unavailable on this platform.");
	return false;
#endif
}

TUniquePtr<IVideoFrameReader> IVideoFrameReader::Create()
{
	EVideoBackend Backend = EVideoBackend::MediaFoundation;
	FString Unused;
	if (!GetSelectedVideoBackend(Backend, Unused))
	{
		return nullptr;
	}
	if (Backend == EVideoBackend::Ffmpeg)
	{
		return CreateFfmpegVideoFrameReader();
	}
#if MEDIATOOLSET_WITH_MEDIA_FOUNDATION
	return CreateMediaFoundationVideoFrameReader();
#else
	return nullptr;
#endif
}
}
