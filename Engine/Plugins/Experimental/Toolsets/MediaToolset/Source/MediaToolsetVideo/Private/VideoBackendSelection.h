// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "MediaToolsetVideo/VideoFrameReader.h"
#include "Templates/UniquePtr.h"

namespace UE::MediaToolsetVideo
{
	enum class EVideoBackend : uint8
	{
		MediaFoundation,
		Ffmpeg,
	};

	/** The backend's name as r.MediaToolsetVideo.Backend spells it. */
	const TCHAR* LexToString(EVideoBackend Backend);

	/**
	 * The backend r.MediaToolsetVideo.Backend selects, with auto resolved for this build. False with OutError naming
	 * the value when it is not one the cvar accepts.
	 */
	bool GetSelectedVideoBackend(EVideoBackend& OutBackend, FString& OutError);

#if MEDIATOOLSET_WITH_MEDIA_FOUNDATION
	/** The Media Foundation reader, whatever r.MediaToolsetVideo.Backend says. */
	TUniquePtr<IVideoFrameReader> CreateMediaFoundationVideoFrameReader();
#endif
}
