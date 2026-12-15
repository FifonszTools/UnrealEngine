// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "Templates/SharedPointer.h"

class FEditorViewportClient;
class FEntityPrefabToolkit;
class SEditorViewport;
class SOverlay;

namespace UE::EntityPrefabEditor
{
	/** A prefab editor viewport building its overlay */
	struct FViewportOverlayContext
	{
		/** Widgets added here draw over this viewport only, and are destroyed with it */
		TSharedRef<SOverlay> Overlay;

		/** Layout changes (split, maximize) create new viewports, which build their overlays again */
		TSharedRef<SEditorViewport> Viewport;

		/** Renders the prefab preview world with the prefab editor's mode tools */
		TSharedRef<FEditorViewportClient> ViewportClient;

		/** The prefab editor hosting the viewport */
		TWeakPtr<FEntityPrefabToolkit> Toolkit;
	};

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnPopulateViewportOverlay, const FViewportOverlayContext& /*Context*/);

	/**
	 * Broadcast when a prefab editor viewport builds its overlay, for widgets shown in every viewport
	 * (AddViewportOverlayWidget only reaches the focused one). Existing viewports are not revisited.
	 */
	ENTITYPREFABEDITOR_API FOnPopulateViewportOverlay& OnPopulateViewportOverlay();
}
