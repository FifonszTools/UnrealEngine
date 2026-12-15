// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"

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
	 * class default object, if the asset's editor could not be opened, if it opened but the
	 * object was not found in it, or if the asset is revealed but the Content Browser hides it, for
	 * example because its folder or class permission lists exclude it.
	 */
	UNREALED_API bool ShowObject(const FSoftObjectPath& ObjectPath, FString* OutFailureReason = nullptr);

	/**
	 * Whether ShowObject reveals the object in the Content Browser rather than opening an editor,
	 * decided without loading anything, so a link can say where it goes before it is followed.
	 * @param ObjectPath The object ShowObject would show. Redirected paths are followed.
	 * @return False if ShowObject would open an editor, would find no asset at the path, or would
	 * reveal an asset the Content Browser hides.
	 */
	UNREALED_API bool ShowsObjectInContentBrowser(const FSoftObjectPath& ObjectPath);

	/**
	 * Reveals in the Content Browser the asset that ShowObject would show, without opening an editor
	 * or loading the asset: the asset itself, the asset an object is inside, or the Blueprint of a
	 * generated class or class default object.
	 * @param ObjectPath The object whose asset to reveal. Redirected paths are followed.
	 * @param OutFailureReason If set, receives why nothing was revealed.
	 * @return False if there is no editor, if no asset was found at the path, if the path is in a
	 * native class or its class default object, or if the Content Browser hides the asset.
	 */
	UNREALED_API bool RevealObjectInContentBrowser(const FSoftObjectPath& ObjectPath, FString* OutFailureReason = nullptr);

	/**
	 * Opens the asset that ShowObject would show in its editor, including an asset that ShowObject
	 * only reveals in the Content Browser. An asset that can't be edited, such as cooked content,
	 * opens read-only, as the Recent Assets menu opens it, and one that can't be opened at all is
	 * revealed in the Content Browser instead. A map, or anything inside it, is only revealed,
	 * because opening a map reloads the level without asking to save it. Anything else ShowObject
	 * opens is shown as ShowObject shows it.
	 * @param ObjectPath The object whose asset to open. Redirected paths are followed.
	 * @param OutFailureReason If set, receives why nothing was opened or revealed.
	 * @return False if there is no editor, if no asset was found at the path, if the path is in a
	 * native class or its class default object, or if the asset is to be revealed and the Content
	 * Browser hides it. Otherwise as ShowObject for an object it opens.
	 */
	UNREALED_API bool OpenObjectEditor(const FSoftObjectPath& ObjectPath, FString* OutFailureReason = nullptr);

	/**
	 * The name of the asset type whose editor OpenObjectEditor opens, such as "Canvas", decided
	 * without loading the asset, so a link can name where it goes before it is followed. Whether the
	 * asset can be edited or viewed is only known once it is loaded, so an asset that OpenObjectEditor
	 * turns out to reveal instead, such as cooked content, is named too.
	 * @param ObjectPath The object OpenObjectEditor would open. Redirected paths are followed.
	 * @return Unset if OpenObjectEditor would only reveal the asset, as for a map, or would find no
	 * asset at the path. Empty if the asset's type has no name.
	 */
	UNREALED_API TOptional<FText> GetObjectEditorName(const FSoftObjectPath& ObjectPath);
}
