// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "DataStorage/CommonTypes.h"
#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#include "A2UIFeatures.generated.h"

namespace UE::A2UI
{
	class IA2UISurfaceProvider;
}

namespace UE::Editor::DataStorage
{
	class ICoreProvider;
}

namespace UE::Editor::DataStorage::FeatureOrchestrator
{
	class IFeatureSpaceStore;
}

/**
 * A2UI Features: Feature Orchestrator features and spaces as files, for an A2UI surface.
 *
 * A host registers a surface with a folder of feature files and a folder of space files (RegisterSurface), and publishes
 * an FA2UIFeatureHostScope on the scope its orchestrator panes are built under. Only those panes get the surface's
 * features and spaces.
 *
 * A feature file is one feature factory:
 *
 *   {id, displayName, available, relevant, contextualTabs, tabs, menus, toolbar, components}
 *
 * - available, relevant: a literal, binding or call against the key's data model, for IsAvailable and
 *   IsContextuallyRelevant. Available by default; never contextually relevant without relevant.
 * - tabs: [{id, title, tooltip, icon, root, placement}]. Each draws the component root of the feature's own components
 *   for the key. placement {relativeTo: center, left, right, bottom or a tab id; position: before, after, left, right,
 *   above or below} is where it first opens in a space that doesn't place it.
 * - contextualTabs: the tabs ShowContextually opens and HideContextually closes.
 * - menus: as a MenuBar component's: [{label, tooltip, items | toolMenu}], added to the pane's menu bar
 *   (FFeatureOrchestratorHostScope::MenuBarName). A Window menu only places the pane's own.
 * - toolbar: {<location>: [items] | {section, label, insert, items}}, items as a ToolBar component's. A location is the
 *   ToolMenus menu of a toolbar its host draws: the host documents its names, and this passes them on as they are.
 *   insert {name, position: before | after | first | last} places the section against a section of that toolbar, such
 *   as one of the host's own, as FToolMenuInsert does; section names it (the feature's id by default).
 *
 * Menus and toolbar items are contributed as ToolMenus entries (FMenuContribution): each menu is a submenu entry of the
 * menu bar, named by its label, and its items are sections of "<menu bar>.<label>" (a heading starts a section; the
 * first is named by the feature's id); a toolbar's items are one section, named by the feature's id. Entries are named
 * by their labels, so a static ToolMenus extension can place its own entries among them.
 * - components: the feature's A2UI components, which its tabs, menus and toolbar items bind and act through the surface's
 *   data model and actions.
 *
 * A space file is one Feature Space, holding a layout of tabs from any feature:
 *
 *   {id, displayName, tooltip, priority, canCustomize, layout, optional, contextual}
 *
 * - layout: the tab manager's own layout JSON, or the shorthand {orientation, tabs: [{tab, stack, size, paneSize,
 *   active, state, optional}]}: the orientation splits the stacks, entries naming the same stack share a tab well, and
 *   "outer/inner" names a pane of a stack split across the orientation. state is open (the default), closed or contextual.
 * - optional, contextual: tab ids the space is available without, and the ones it places for when they are relevant.
 *
 * User-saved spaces are stored by the Feature Orchestrator: set the host scope's SpacesKey to the surface's id.
 *
 * Features and spaces are shared by every key. A feature published over MCP is kept under the project's Saved directory
 * and replaces the shipped one with its id until it is restored.
 */
namespace UE::A2UIFeatures
{

/** Makes the surface's feature and space files available: loads them, registers a factory per feature, and follows changes. */
A2UIFEATURES_API void RegisterSurface(FName SurfaceId, const FString& FeaturesDirectory, const FString& SpacesDirectory);

A2UIFEATURES_API void UnregisterSurface(FName SurfaceId);

}

/**
 * Scope data a host publishes on the scope its orchestrator panes are built under: the surface they show, and how a pane's
 * target becomes the surface's key. The surface's features and spaces are only available to panes that find one.
 */
USTRUCT(meta = (DisplayName = "A2UI Feature Host Scope"))
struct A2UIFEATURES_API FA2UIFeatureHostScope : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	TSharedPtr<UE::A2UI::IA2UISurfaceProvider> Provider;

	/** The key a pane's target row is shown as; empty when the row isn't one the surface shows. */
	TFunction<FString(const UE::Editor::DataStorage::ICoreProvider&, UE::Editor::DataStorage::RowHandle)> GetKey;

	/** What a show action in a feature's components does: navigate to the key. */
	TFunction<void(const FString&)> ShowKey;

	/** What a close action does. */
	TFunction<void()> RequestClose;
};
