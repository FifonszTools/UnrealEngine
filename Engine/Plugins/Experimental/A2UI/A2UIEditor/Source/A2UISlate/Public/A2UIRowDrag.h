// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"

namespace UE::A2UI
{

/** The tooltip of the row being dragged from a ReorderableList, a Table or a Tree; empty when no such drag is on. */
A2UISLATE_API FString GetRowDragTooltip();

/** True when a row is being dragged and the place under the pointer takes it. */
A2UISLATE_API bool IsRowDropOffered();

} // namespace UE::A2UI
