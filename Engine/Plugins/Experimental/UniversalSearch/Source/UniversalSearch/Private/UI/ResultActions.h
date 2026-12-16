// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "DataStorage/Handles.h"
#include "Internationalization/Text.h"
#include "Templates/SharedPointer.h"
#include "Textures/SlateIcon.h"

class FDragDropOperation;
class SWidget;

namespace UE::Editor::DataStorage { class ICoreProvider; }

/** Runs TEDS actions on Universal Search results. */
namespace UE::UniversalSearch::UI::ResultActions
{
	/** One of the operations that can carry out an action, e.g. the Verse Class Editor for Open. */
	struct FChoice
	{
		UE::Editor::DataStorage::RowHandle Operation;
		FText Label;
		/** What the operation does, or why it can't run. */
		FText Tooltip;
		bool bCanRun = false;
	};

	/** A TEDS action that applies to a result. */
	struct FEntry
	{
		UE::Editor::DataStorage::RowHandle Action;
		FText Label;
		/** The action's tooltip, or why it can't run. */
		FText Tooltip;
		FSlateIcon Icon;
		bool bCanRun = false;
		bool bIsDefault = false;
		/** The operations to pick from when more than one can carry out the action, in the order they're tried. */
		TArray<FChoice> Choices;
		/** Runs only this operation of the action, e.g. for an "Open in Code Editor" entry. Invalid to run the action's first operation that can run. */
		UE::Editor::DataStorage::RowHandle Operation = UE::Editor::DataStorage::InvalidRowHandle;
	};

	/**
	 * Lists the TEDS actions that apply to the data row, the default one first. Only actions that take you to it or tell you where it is
	 * (Open, Browse To, Focus, Select, Copy Path, Reference Viewer), none that change it.
	 */
	void GetEntries(TArray<FEntry>& OutEntries, UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle DataRow);

	/**
	 * Builds a menu with the TEDS actions that apply to the data row, and "<Action> With" submenus to pick among their operations.
	 * Actions that can't run are disabled, with the reason as tooltip.
	 * @param ExtraMenu The menu to show instead when no action applies, e.g. the menu of the result's own label widget.
	 * @return Null if there's nothing to show.
	 */
	TSharedPtr<SWidget> MakeMenu(UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle DataRow,
		TSharedPtr<SWidget> ExtraMenu = nullptr);

	/**
	 * A drag for an asset or Verse class row: the same asset drag the Content Browser and the Placement panel start (a prefab's asset, or
	 * the class), so the viewport's drop operations decide what dropping it does. Null for other rows.
	 */
	TSharedPtr<FDragDropOperation> MakePlaceDragDrop(UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle DataRow);

	/** Runs the default action of the data row (the first of Open, Focus, Browse To and Select that applies) with RunAfterMenus. Returns false if it has none. */
	bool RunDefault(UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle DataRow);

	/**
	 * Shows the data row in the editor before an action runs on it, so the action's effect can be seen: selects it and frames it,
	 * with the Select and Focus actions, when they apply.
	 */
	void Reveal(UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle Action, UE::Editor::DataStorage::RowHandle DataRow);

	/**
	 * Runs an action on the data row and shows a notification if it didn't apply. Returns true if it applied.
	 * @param Operation Only this operation of the action, instead of the first that can run.
	 */
	bool Run(UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle Action, UE::Editor::DataStorage::RowHandle DataRow,
		UE::Editor::DataStorage::RowHandle Operation = UE::Editor::DataStorage::InvalidRowHandle);

	/**
	 * Runs an action once the active window isn't a menu, such as the palette or a context menu, after revealing its target. Actions
	 * find their target through the active window: Browse To opens the Content Drawer of its status bar.
	 */
	void RunAfterMenus(UE::Editor::DataStorage::RowHandle Action, UE::Editor::DataStorage::RowHandle DataRow,
		UE::Editor::DataStorage::RowHandle Operation = UE::Editor::DataStorage::InvalidRowHandle);
}
