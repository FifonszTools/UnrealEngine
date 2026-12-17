// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Misc/CoreMiscDefines.h"

class IRenderResourcePayloadSource;

namespace UE::RenderResource
{
	/** Replaces the process's payload source while alive, for tests. Not nestable; renderer steps in flight see the swap at their next call. */
	class FScopedPayloadSourceOverride
	{
	public:
		RENDERRESOURCEFRAMEWORK_API explicit FScopedPayloadSourceOverride(IRenderResourcePayloadSource& Override);
		RENDERRESOURCEFRAMEWORK_API ~FScopedPayloadSourceOverride();

		UE_NONCOPYABLE(FScopedPayloadSourceOverride);
	};
}

#endif
