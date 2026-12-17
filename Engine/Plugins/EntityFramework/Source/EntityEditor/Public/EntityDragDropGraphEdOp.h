// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DragAndDrop/ActorDragDropGraphEdOp.h"

struct FAssetViewDragAndDropExtender;
class FDelegateHandle;

namespace verse { class entity; }

namespace UE {

/**
 * Drag operation that deals with dragging an entity.
 * 
 * For now this just inherits from FActorDragDropGraphEdOp so that it can be used in the existing
 * outliner with proxy actors. However handlers can look for this class to handle entity drops, and
 * the class stores the entity to avoid having handlers deal with AEntityProxyActor.
 */ 
class FEntityDragDropGraphEdOp : public FActorDragDropGraphEdOp
{
public:
	DRAG_DROP_OPERATOR_TYPE(FEntityDragDropGraphEdOp, FActorDragDropGraphEdOp);

	// Entities that we're dragging
	TArray<TWeakObjectPtr<verse::entity>> Entities;

	/**
	 * Sets up the content browser extender needed to make drags of the op onto the content browser 
	 * trigger a prefab creation dialog.
	 * 
	 * @param OnDropHandleOut This should be stored and passed to RemoveContentBrowserExtender in order to
	 *  remove the extender later.
	 */ 
	static bool AddContentBrowserExtender(FDelegateHandle& OnDropHandleOut);

	static void RemoveContentBrowserExtender(FDelegateHandle& OnDropHandle);
};
}// end namespace UE