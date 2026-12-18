// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/ValueOrError.h"
#include "Textures/SlateIcon.h"
#include "UObject/NameTypes.h"

class FJsonObject;
class FJsonValue;

namespace UE::A2UI
{

class FA2UICatalog;

/** A layout a provider keeps for one key itself, such as a layout file found for a class. */
struct FA2UIKeyLayout
{
	/** Names this version of the layout: it must change when the layout does, so open surfaces redraw it. */
	FString Uri;

	TArray<TSharedPtr<FJsonValue>> Components;

	TArray<FString> ValuePaths;
};

/**
 * What the A2UI editor needs to show and edit one kind of surface. A surface shows one subject, named by a
 * key (a Verse class path, an asset path...): the provider builds the data model for a key, names the
 * layout and action scripts that go with it, and scopes an action's edits for undo. Register one with
 * IA2UIEditorModule; the editor then offers a window for it, serves it over MCP and hot-reloads its layout.
 */
class IA2UISurfaceProvider
{
public:
	virtual ~IA2UISurfaceProvider() = default;

	/** The surface id, as A2UI clients and the MCP tools name it, e.g. verse_class. */
	virtual FName GetSurfaceId() const = 0;

	/** The data-model field and action-context key that carry the shown key, e.g. classPath. */
	virtual FString GetKeyField() const = 0;

	/** The window and menu entry title. */
	virtual FText GetDisplayName() const = 0;

	/** The window and menu entry icon, also the tab icon of a layout tab that names none. */
	virtual FSlateIcon GetIcon() const = 0;

	/** The ToolMenus menu the entry opening the window is added to, e.g. LevelEditor.MainMenu.Verse. */
	virtual FName GetMenuName() const = 0;

	/** The section of that menu. */
	virtual FName GetMenuSection() const = 0;

	/** An action script the menu entry runs in place of opening a window without a key: a pick that then opens the window on the picked key. Empty when the entry opens a window directly. */
	virtual FString GetOpenScript() const { return FString(); }

	/** The layout file drawn for every key without a published layout; reloaded when it changes on disk. */
	virtual FString GetDefaultLayoutFilename() const = 0;

	/** The folder of the .py scripts a run_python action or a python function may name. */
	virtual FString GetActionsDirectory() const = 0;

	/** The text served at a2ui://<surface id>/authoring: the data model, actions and components a layout can use. */
	virtual FString GetAuthoringGuideText() const = 0;

	/**
	 * The data model for a key. ValuePaths are the extra paths a published layout asked for. The editor stamps
	 * /revision and /message on the result itself.
	 */
	virtual TValueOrError<TSharedRef<FJsonObject>, FString> BuildDataModel(const FString& Key, const TArray<FString>& ValuePaths) const = 0;

	/** Marks the member an action's newFieldName names in a freshly built data model, so a renderer can open its editor once. */
	virtual void ApplyNewFieldName(FJsonObject& DataModel, const FString& NewFieldName) const = 0;

	/** The client-state path a panel writes an action's newFieldName into, which the layout binds to the member it opens. */
	virtual FString GetNewFieldClientPath() const { return TEXT("/ui/editing"); }

	/** The message shown for an exception an action script raised; a provider strips the prefixes its own tools add. */
	virtual FString DescribeActionError(const FString& ErrorText) const = 0;

	/** The one-line summary an MCP client without A2UI gets with the data model. */
	virtual FString GetTextSummary(const FString& Key, const FJsonObject& DataModel) const = 0;

	/** Adds the surface's own components to a renderer catalog, over the basic ones. */
	virtual void RegisterComponents(FA2UICatalog& Catalog) const = 0;

	/**
	 * Runs a script action's edits inside whatever makes them one undo step for this key. Action answers false when the
	 * script failed: the scope then cancels, putting back what the script changed when it can.
	 */
	virtual void RunInActionScope(const FString& Key, const FText& Description, TFunctionRef<bool()> Action) const = 0;

	/**
	 * The keys whose change stales the data model built for Key, besides Key itself: for a class, its supertypes. By
	 * default the strings of the model's "dependsOn" array.
	 */
	A2UIEDITOR_API virtual void GetDependencies(const FString& Key, const FJsonObject& DataModel, TArray<FString>& OutKeys) const;

	/**
	 * A layout of the provider's own for Key, drawn in place of the default layout; a layout published for the key
	 * still comes first. False when the provider has none for the key.
	 */
	virtual bool FindKeyLayout(const FString& Key, FA2UIKeyLayout& OutLayout) const { return false; }
};

} // namespace UE::A2UI
