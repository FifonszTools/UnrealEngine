// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "HAL/Platform.h"
#include "Templates/SharedPointer.h"

#define UE_API DOODLEEDITOR_API

class SEditorViewport;
class UObject;

namespace UE::Doodle
{

class IEditorContext;
class SEditorOverlay;
struct FDoodleScene;
struct FShareRequest;

/** What OpenViewportOverlay opens the doodle overlay with */
struct FViewportOverlayArgs
{
	/** Host of the overlay. Null for the context that MakeViewportEditorContext makes for the viewport. */
	TSharedPtr<IEditorContext> Context;

	/**
	 * Called after the overlay closes, whether the user or CloseViewportOverlay closed it. Not called if the viewport is destroyed while the overlay is open.
	 * The closed overlay and its mode are still alive during the call. To open an overlay in the same viewport, wait for a later tick, or the mode of the closed one can remove the hotkeys of the new one.
	 */
	FSimpleDelegate OnClosed;
};

/**
 * Makes the context that hosts a doodle overlay in the viewport. It captures the viewport's pixels and tells the objects the viewport shows under the drawings.
 * @param InProviderScope The object the overlay's drawings are scoped by. Null for the world of the viewport.
 */
[[nodiscard]] UE_API TSharedRef<IEditorContext> MakeViewportEditorContext(TSharedRef<SEditorViewport> InEditorViewport, UObject* InProviderScope = nullptr);

/** Opens the doodle overlay in the viewport, with the host that SetViewportOverlayHost set for it, if any. Returns the overlay (already opened or newly opened), or null. */
UE_API TSharedPtr<SEditorOverlay> OpenViewportOverlay(TSharedPtr<SEditorViewport> InEditorViewport);

/**
 * Opens the doodle overlay in the viewport with the given args. An overlay that is already open is returned as it is, and the args are not used.
 * Returns null while all the overlays close, for example from an OnClosed that runs then.
 */
UE_API TSharedPtr<SEditorOverlay> OpenViewportOverlay(TSharedPtr<SEditorViewport> InEditorViewport, FViewportOverlayArgs InArgs);

/**
 * Sets the host that the doodle button of the viewport's toolbar and OpenViewportOverlay without args open the overlay with.
 * It stays set until ClearViewportOverlayHost, or until the viewport is destroyed. An overlay that is already open keeps its host.
 * @param InArgs The host. Its context must be set.
 */
UE_API void SetViewportOverlayHost(TSharedPtr<SEditorViewport> InEditorViewport, FViewportOverlayArgs InArgs);

/** Clears the host that SetViewportOverlayHost set for the viewport. An overlay that is already open keeps its host. */
UE_API void ClearViewportOverlayHost(TSharedPtr<SEditorViewport> InEditorViewport);

/** Closes the doodle overlay open in the viewport. Returns false if it is not open. */
UE_API bool CloseViewportOverlay(TSharedPtr<SEditorViewport> InEditorViewport);

/** Returns the doodle overlay open in the viewport, or null if it is not open. */
UE_API TSharedPtr<SEditorOverlay> FindViewportOverlay(TSharedPtr<const SEditorViewport> InEditorViewport);

/** Finds the scratch scene of the default mode in the viewport's overlay */
UE_API const FDoodleScene* FindViewportScratchScene(TSharedPtr<const SEditorViewport> InEditorViewport);

/** Finds the editor viewport associated with the given share request, if any. */
UE_API TSharedPtr<SEditorViewport> FindEditorViewport(const FShareRequest& InRequest);

/** Finds the editor viewport associated with the given editor context, if any. */
UE_API TSharedPtr<SEditorViewport> FindEditorViewport(const IEditorContext& InContext);

} // UE::Doodle

#undef UE_API
