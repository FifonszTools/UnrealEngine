// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"

struct FSoftObjectPath;

namespace UE::Editor
{
	/**
	 * Shows an asset, or an object inside one, to the user, without loading an asset just to reveal it.
	 * A Blueprint opens its editor. Any other asset is revealed in the Content Browser. So is a
	 * map, for anything inside it, because opening a map reloads the level without asking to save
	 * it. Anything inside another asset opens that asset's editor, and a Blueprint graph or node is
	 * also focused, as a Find in Blueprints result is. A Blueprint's generated class or class
	 * default object, or anything inside them, opens the Blueprint's editor.
	 * @param ObjectPath The object to show. Redirected paths are followed.
	 * @param OutFailureReason If set, receives why the object was not shown.
	 * @return False if no asset was found at the path, if the path is in a native class or its
	 * class default object, if the asset's editor could not be opened, or if it opened but the
	 * object was not found in it.
	 */
	UNREALED_API bool ShowObject(const FSoftObjectPath& ObjectPath, FString* OutFailureReason = nullptr);

	/**
	 * Whether ShowObject reveals the object in the Content Browser rather than opening an editor,
	 * decided without loading anything, so a link can say where it goes before it is followed.
	 * @param ObjectPath The object ShowObject would show. Redirected paths are followed.
	 * @return False if ShowObject would open an editor or would find no asset at the path.
	 */
	UNREALED_API bool ShowsObjectInContentBrowser(const FSoftObjectPath& ObjectPath);

	/**
	 * Reveals in the Content Browser the asset that ShowObject would show, without opening an editor
	 * or loading the asset: the asset itself, the asset an object is inside, or the Blueprint of a
	 * generated class or class default object.
	 * @param ObjectPath The object whose asset to reveal. Redirected paths are followed.
	 * @param OutFailureReason If set, receives why nothing was revealed.
	 * @return False if there is no editor, if no asset was found at the path, or if the path is in a
	 * native class or its class default object.
	 */
	UNREALED_API bool RevealObjectInContentBrowser(const FSoftObjectPath& ObjectPath, FString* OutFailureReason = nullptr);
}
