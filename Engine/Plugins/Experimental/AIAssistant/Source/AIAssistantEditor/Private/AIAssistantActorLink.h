// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"

#include "AIAssistantAssetTypes.h"

class AActor;
class FDragDropOperation;
struct FAssetData;
struct FSoftObjectPath;

namespace UE::AIAssistant
{
	// The actor in the editor's level that ObjectPath names, or that owns the component ObjectPath names. Null when the
	// path names no loaded actor in the editor's level, such as one in a level that is not open.
	AActor* FindLinkedActor(const FSoftObjectPath& ObjectPath);

	// Whether ObjectPath names an actor in a level, such as L_Main.L_Main:PersistentLevel.StaticMeshActor_3, whether or
	// not the level is open: a path with an object below a top-level subobject of a map asset, which includes a map that
	// is loaded but was never saved. When the path's object is loaded, it must be an actor or inside one, so a loaded
	// level's other contents, such as its BSP model, don't count. In a level that isn't loaded they can't be told apart.
	bool NamesActorInLevel(const FSoftObjectPath& ObjectPath);

	// Whether the editor's world has the level ObjectPath is in open, as its persistent level or a sublevel.
	bool IsLinkedLevelOpen(const FSoftObjectPath& ObjectPath);

	// The type a chip shows for Actor, as the editor names its class, such as Static Mesh Actor.
	FString GetActorTypeName(const AActor& Actor);

	// The assets the Outliner's Browse to Asset(s) shows for Actor: its Browse to Asset override, else its referenced
	// top-level assets. Leaves out assets the Content Browser hides.
	TArray<FAssetData> GetBrowseToAssets(const AActor& Actor);

	// The notice to show when ObjectPath names an actor in a level that FindLinkedActor doesn't find, so the user learns
	// why nothing was selected. Empty when the path names no actor in a level.
	FText GetActorLinkNotice(const FSoftObjectPath& ObjectPath);

	// Select the actor ObjectPath names in the level viewport and the Outliner, as clicking it in the Outliner does,
	// without moving the camera. During a play session, select its counterpart in the play world when it has one. Show a notice when the actor can't be selected, or the one GetActorLinkNotice gives when
	// it isn't found. Return false when the caller should still show the path as an asset: when it names nothing inside a
	// map, and, after the notice, when its level isn't open.
	bool ShowLinkedActor(const FSoftObjectPath& ObjectPath);

	// The actors in the editor's level that an Outliner drag carries, each with its label, object path and type. Unset
	// when the drag carries none, such as one from a play session's Outliner.
	TOptional<TArray<FAssistantAssetRef>> GetDraggedActors(const FDragDropOperation& Operation);
}
