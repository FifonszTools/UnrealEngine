// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityPrefabViewportExtensions.h"

namespace UE::EntityPrefabEditor
{

FOnPopulateViewportOverlay& OnPopulateViewportOverlay()
{
	static FOnPopulateViewportOverlay Delegate;
	return Delegate;
}

} // namespace UE::EntityPrefabEditor
