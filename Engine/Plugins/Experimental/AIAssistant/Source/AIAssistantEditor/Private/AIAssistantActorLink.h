// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"

#include "AIAssistantAssetTypes.h"

class AActor;
class FDragDropOperation;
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

	// The type a chip shows for Actor, as the editor names its class, such as Static Mesh Actor.
	FString GetActorTypeName(const AActor& Actor);

	// The actors in the editor's level that an Outliner drag carries, each with its label, object path and type. Unset
	// when the drag carries none, such as one from a play session's Outliner.
	TOptional<TArray<FAssistantAssetRef>> GetDraggedActors(const FDragDropOperation& Operation);
}
