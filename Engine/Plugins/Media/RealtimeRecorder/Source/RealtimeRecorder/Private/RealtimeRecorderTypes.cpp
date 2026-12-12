// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RealtimeRecorderTypes.h"

#include "Math/UnrealMathUtility.h"

namespace UE::RealtimeRecorder
{
	const TCHAR* LexToString(ECapturePoint Value)
	{
		switch (Value)
		{
		case ECapturePoint::Presented: return TEXT("Presented");
		case ECapturePoint::Rendered: return TEXT("Rendered");
		}
		return TEXT("Unknown");
	}

	const TCHAR* LexToString(EVideoCodec Value)
	{
		switch (Value)
		{
		case EVideoCodec::H264: return TEXT("H264");
		case EVideoCodec::VP9: return TEXT("VP9");
		}
		return TEXT("Unknown");
	}

	const TCHAR* LexToString(EAudioCodec Value)
	{
		switch (Value)
		{
		case EAudioCodec::Auto: return TEXT("Auto");
		case EAudioCodec::AAC: return TEXT("AAC");
		case EAudioCodec::Opus: return TEXT("Opus");
		}
		return TEXT("Unknown");
	}

	const TCHAR* LexToString(ERecordingState Value)
	{
		switch (Value)
		{
		case ERecordingState::Opening: return TEXT("Opening");
		case ERecordingState::Recording: return TEXT("Recording");
		case ERecordingState::Finalizing: return TEXT("Finalizing");
		case ERecordingState::Finalized: return TEXT("Finalized");
		case ERecordingState::Discarded: return TEXT("Discarded");
		case ERecordingState::Failed: return TEXT("Failed");
		}
		return TEXT("Unknown");
	}

	const TCHAR* LexToString(EStopReason Value)
	{
		switch (Value)
		{
		case EStopReason::None: return TEXT("None");
		case EStopReason::Requested: return TEXT("Requested");
		case EStopReason::DurationLimit: return TEXT("DurationLimit");
		case EStopReason::ViewportClosed: return TEXT("ViewportClosed");
		case EStopReason::DiskSpace: return TEXT("DiskSpace");
		case EStopReason::Error: return TEXT("Error");
		case EStopReason::Shutdown: return TEXT("Shutdown");
		}
		return TEXT("Unknown");
	}

	FIntPoint FitEncodeSize(FIntPoint SourceSize, int32 MaxLongEdge)
	{
		if (SourceSize.X < 2 || SourceSize.Y < 2)
		{
			return FIntPoint::ZeroValue;
		}
		FIntPoint Size = SourceSize;
		const int32 LongEdge = FMath::Max(SourceSize.X, SourceSize.Y);
		if (MaxLongEdge > 0 && LongEdge > MaxLongEdge)
		{
			Size.X = static_cast<int32>(static_cast<int64>(SourceSize.X) * MaxLongEdge / LongEdge);
			Size.Y = static_cast<int32>(static_cast<int64>(SourceSize.Y) * MaxLongEdge / LongEdge);
		}
		return Size.X < 2 || Size.Y < 2 ? FIntPoint::ZeroValue : FIntPoint(Size.X & ~1, Size.Y & ~1);
	}
}
