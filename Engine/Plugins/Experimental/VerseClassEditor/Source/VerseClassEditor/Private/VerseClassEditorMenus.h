// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"

#include "VerseClassEditorMenus.generated.h"

class SVerseClassEditor;

/**
 * The context the Verse Class Editor's menus and toolbar are generated with, beside the orchestrator's: the document tab
 * they are for, whose native entries (Open Tabs, the navigation bar, the space picker) the toolbar draws.
 */
UCLASS()
class UVerseClassEditorMenuContext : public UObject
{
	GENERATED_BODY()

public:
	TWeakPtr<SVerseClassEditor> Editor;
};

namespace UE::VerseClassEditor::Menus
{
	inline const FName ToolbarName("VerseClassEditor.Toolbar");

	inline const FName NavigationSection("Navigation");
	inline const FName SpacesSection("Spaces");

	/** The entries of the Navigation section. */
	inline const FName OpenTabsEntry("OpenTabs");
	inline const FName NavigationBarEntry("NavigationBar");

	/**
	 * The menu the editor's navigation breadcrumbs open when right-clicked. Its parent is the navigation context's default
	 * breadcrumb menu, whose entries it keeps.
	 */
	inline const FName BreadcrumbMenuName("VerseClassEditor.BreadcrumbContextMenu");
	inline const FName BreadcrumbTabsSection("Tabs");

	/** Registers the toolbar with its native sections, if it isn't yet. */
	void RegisterToolbar();

	/** Registers the breadcrumb context menu, if it isn't yet. */
	void RegisterBreadcrumbMenu();

	/** Removes what RegisterToolbar and RegisterBreadcrumbMenu registered. */
	void UnregisterMenus();
}
