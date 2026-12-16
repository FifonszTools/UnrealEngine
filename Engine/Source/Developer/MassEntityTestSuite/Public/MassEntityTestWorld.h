// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "Engine/EngineBaseTypes.h"
#include "UObject/NameTypes.h"

class UWorld;

#define UE_API MASSENTITYTESTSUITE_API

namespace UE::Mass::Testing
{

/**
 * A rooted PIE world for one test, in a world context of its own, in the requested net mode and never ticked. Its world
 * subsystems have received OnWorldBeginPlay. Editor only, because the PIE net mode can only be set in the editor.
 */
class FScopedTestWorld final
{
public:
	struct FParams
	{
		FName WorldName;

		/** Applied before InitWorld, which picks the subsystems the world creates from it. */
		ENetMode NetMode = NM_Standalone;

		/**
		 * Gives the world its scenes and a physics scene. Server worlds need one, since some engine subsystems create
		 * physics callbacks at begin play.
		 */
		bool bCreatePhysicsScene = false;
	};

	UE_API explicit FScopedTestWorld(const FParams& Params);
	UE_API ~FScopedTestWorld();

	FScopedTestWorld(const FScopedTestWorld&) = delete;
	FScopedTestWorld& operator=(const FScopedTestWorld&) = delete;

	/** Never null. */
	UWorld* GetWorld() const
	{
		return World;
	}

private:
	UWorld* World = nullptr;
};

} // namespace UE::Mass::Testing

#undef UE_API

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
