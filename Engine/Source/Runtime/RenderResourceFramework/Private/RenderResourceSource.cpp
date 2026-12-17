// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderResourceSource.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(RenderResourceSource)

#if WITH_EDITOR

namespace UE::RenderResource
{
	struct FBuildInputContextAccess
	{
		static FBuildInputContext Make(const ITargetPlatform* TargetPlatform)
		{
			return FBuildInputContext(TargetPlatform);
		}
	};

	FBuildInput MakeBuildInput(const IRenderResourceSource& Source, const ITargetPlatform* TargetPlatform)
	{
		check(IsInGameThread());
		return Source.MakeBuildInput(FBuildInputContextAccess::Make(TargetPlatform));
	}
}

#endif
