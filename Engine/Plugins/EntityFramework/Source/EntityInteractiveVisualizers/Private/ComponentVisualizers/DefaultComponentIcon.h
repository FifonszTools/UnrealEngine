// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Templates/Function.h"

class UTexture2D;

namespace verse
{
	class entity;
	class transform_component;
}

namespace UE::InteractiveVisualizers::Entity
{
	/**
	 * A transform component gets the default icon while an entity using it has nothing else visible in the editor.
	 * Its entity uses it, and so do the descendants that have no transform component of their own.
	 */
	void StartupDefaultComponentIcons();
	void ShutdownDefaultComponentIcons();

	/** Requests a new look at the transform Entity uses, on the next tick. Game thread only. */
	void MarkDefaultComponentIconDirty(const verse::entity* Entity);
	void MarkDefaultComponentIconDirtyForRow(UE::Editor::DataStorage::RowHandle EntityRow);

	/** Visits Transform's entity, then the descendants using Transform, until Visitor returns false. */
	void ForEachEntitySharingTransform(const verse::transform_component& Transform, TFunctionRef<bool(const verse::entity&)> Visitor);

	/** Visits the entities Transform's default icon stands for: those sharing it that have no visual of their own. */
	void ForEachEntityOfDefaultIcon(const verse::transform_component& Transform, TFunctionRef<bool(const verse::entity&)> Visitor);

	bool IsEntityVisibleInEditor(const verse::entity& Entity);

	/** The first entity of Transform's default icon that is visible in the editor: what a click on the icon selects. */
	const verse::entity* FindVisibleEntityOfDefaultIcon(const verse::transform_component& Transform);

	/** The icons of an entity and of a component that bring none. Null when they could not be built. Game thread only. */
	UTexture2D* GetDefaultEntityIcon();
	UTexture2D* GetDefaultComponentIcon();
} // namespace UE::InteractiveVisualizers::Entity
