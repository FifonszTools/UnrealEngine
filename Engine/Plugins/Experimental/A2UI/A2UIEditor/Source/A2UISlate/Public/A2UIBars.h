// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "A2UICatalog.h"
#include "Templates/Function.h"

class FMenuBarBuilder;
class FMenuBuilder;
class FToolBarBuilder;
class FTabManager;

namespace UE::A2UI
{

/**
 * Fills a menu bar from a MenuBar component {menus: [{label, tooltip, items} | {label, tooltip, toolMenu, orphanTabs}]}.
 * An item is {label, tooltip, icon, enabled, visible, set, action}, {label, tooltip, icon, items} (a submenu),
 * {separator: true}, {heading: text} (starts a section) or {window: true}, which WindowMenu fills with the host's own
 * panes when given; a menu naming a toolMenu
 * shows that registered editor menu instead of items, generated for TabManager when given, so the editor's Window menu
 * lists the host's panes, and without the editor's orphaned tab spawners unless orphanTabs is true. Items resolve
 * their bindings each time the menu opens.
 */
A2UISLATE_API void BuildMenuBar(const FA2UIBuildContext& Context, FMenuBarBuilder& Builder, TFunction<void(FMenuBuilder&)> WindowMenu = nullptr, const TSharedPtr<FTabManager>& TabManager = nullptr);

/** One menu of a MenuBar component, for a host that builds its menu bar from more than the component. */
struct FA2UIMenuBarMenu
{
	FText Label;
	FText ToolTip;

	/** The registered editor menu it shows, when it is one; empty for a menu of items. */
	FString ToolMenu;

	/** Fills a menu with the items, resolving their bindings each time. Unset for a tool menu. */
	TFunction<void(FMenuBuilder&)> Populate;

	/** Makes the tool menu, generated for the tab manager when given. Unset for a menu of items. */
	TFunction<TSharedRef<SWidget>(const TSharedPtr<FTabManager>&)> MakeMenu;
};

/** The menus of a MenuBar component, each as BuildMenuBar would add it, in order. */
A2UISLATE_API TArray<FA2UIMenuBarMenu> GetMenuBarMenus(const FA2UIBuildContext& Context, TFunction<void(FMenuBuilder&)> WindowMenu = nullptr);

/** The builder a ToolBar item {menu, section, entry} is drawn with; installed by the editor module, which owns ToolMenus. */
A2UISLATE_API void SetToolMenuEntryBuilder(FA2UIComponentBuilder Builder);

/** The builder a MenuBar menu {toolMenu} is drawn with, given the menu's context and the host's tab manager, null when none; installed by the editor module. */
A2UISLATE_API void SetToolMenuBuilder(TFunction<TSharedRef<SWidget>(const FA2UIBuildContext&, const TSharedPtr<FTabManager>&)> Builder);

/** MenuBar and ToolBar {style, items}; an item is as for a menu, or {child: id} for any component, or a tool menu entry. */
A2UISLATE_API void RegisterBarComponents(FA2UICatalog& Catalog);

/** Fills a toolbar builder with {items}  */
A2UISLATE_API void PopulateToolBar(const FA2UIBuildContext& Context, FToolBarBuilder& Builder);

} // namespace UE::A2UI
