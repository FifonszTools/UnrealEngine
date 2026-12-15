// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "DragAndDrop/DecoratedDragDropOp.h"
#include "Templates/Tuple.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace verse { class entity; }

/** Entity rows dragged with Alt held: dropped on a filter row, each entity moves from its row's filter to that filter. */
class FStreamingFilterEntityMoveDragDropOp : public FDecoratedDragDropOp
{
public:
	DRAG_DROP_OPERATOR_TYPE(FStreamingFilterEntityMoveDragDropOp, FDecoratedDragDropOp)

	using FMoveElement = TPair<TWeakObjectPtr<verse::entity>, TWeakObjectPtr<UClass>>;

	/** Each dragged entity with the filter of the row it was dragged from. */
	TArray<FMoveElement> Elements;
};
