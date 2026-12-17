// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_EDITOR

#include "DerivedDataCacheKey.h"
#include "DerivedDataValueId.h"
#include "RenderResourceHandle.h"

namespace UE::RenderResource
{
	/** Where the payload value of a resource lives in the DDC. */
	struct FPayloadLocation
	{
		UE::DerivedData::FCacheKey RecordKey;
		UE::DerivedData::FValueId PayloadValueId;
	};

	/** True when the editor's payload source serves this process (uncooked data). */
	RENDERRESOURCEFRAMEWORK_API bool IsEditorPayloadSourceActive();
}

#endif
