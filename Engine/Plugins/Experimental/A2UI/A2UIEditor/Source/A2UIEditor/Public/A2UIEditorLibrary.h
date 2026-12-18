// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#include "A2UIEditorLibrary.generated.h"

class FJsonObject;
class SWidget;

namespace UE::A2UI
{
class FA2UICatalog;
class FA2UIPointerTestWindow;
class SA2UISurface;
}

/**
 * The A2UI editor for scripts: what the MCP tools, the surface registry and the layout store do, with JSON text in
 * and out, so a surface plugin can test and drive its surface from Python (unreal.A2UIEditorLibrary).
 */
UCLASS()
class A2UIEDITOR_API UA2UIEditorLibrary : public UObject
{
	GENERATED_BODY()

public:
	/** Runs one of the editor's MCP tools (a2ui_surface, a2ui_action, a2ui_publish_surface, a2ui_revision, a2ui_error) with a JSON params object; the whole result object as JSON, empty for an unknown tool or while the A2UIEditorMCP plugin is not loaded. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString RunTool(const FString& ToolName, const FString& ParamsJson);

	/** A surface's data model for a key, as the surface tool builds it, with Message stamped in; empty with OutError set when it cannot be built. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString BuildDataModel(FName SurfaceId, const FString& Key, const FString& Message, FString& OutError);

	/** Runs a surface action with a JSON context object; false when the surface, action or script is unknown. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static bool RunAction(FName SurfaceId, const FString& Name, const FString& ContextJson, FString& OutMessage, FString& OutNewFieldName);

	/** Opens or focuses an editor tab by its spawner id, such as SourceControlChangelists; false when no spawner has it. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static bool InvokeTab(FName TabId);

	/** Opens a window of the surface on Key, as an asset editor opens an asset, or brings the window already showing it to the front; without a key, the last window, or a new one showing nothing. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static void OpenSurface(FName SurfaceId, const FString& Key);

	/**
	 * Navigates to a path, as the navigate action does: in the navigation context of the A2UI action running this script,
	 * else in a new tab. The paths are whatever the context's target providers resolve, such as a Verse class's path.
	 * False, with a warning logged, when the path resolves to nothing, having opened nothing.
	 */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static bool NavigateTo(const FString& Path);

	/** A modal searchable list over ItemsJson, an array of {label, detail, value}; the picked value, empty when dismissed. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString PickFromList(const FString& Title, const FString& ItemsJson);

	/** Resolves a layout property (a literal, a binding or a function call) against a data model given as JSON; {"value": ...}, or {} when it resolves to nothing. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString ResolveDataModelProperty(const FString& DataModelJson, const FString& PropertyJson);

	/** The default layout's template: the two A2UI messages a renderer starts from. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetTemplateText(FName SurfaceId);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetTemplateUri(FName SurfaceId);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetAuthoringUri(FName SurfaceId);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetDataUri(FName SurfaceId);

	/** The template uri a key is drawn with: the default's, or the one published for the key. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetSurfaceTemplateUri(FName SurfaceId, const FString& Key);

	/** The components a renderer gets for a key, as a JSON array. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetSurfaceComponents(FName SurfaceId, const FString& Key);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static TArray<FString> GetCustomValuePaths(FName SurfaceId, const FString& Key);

	/** Publishes a JSON component array for a key ("*" for the default); an empty text restores the default. The problems, empty when accepted. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString SetCustomSurfaceComponents(FName SurfaceId, const FString& Key, const FString& ComponentsJson, const TArray<FString>& ValuePaths);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static void LoadPersistedSurfaces(FName SurfaceId, const FString& Directory);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetPersistedSurfaceDirectory(FName SurfaceId);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetPersistedSurfaceFilename(const FString& Directory, const FString& Key);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetDefaultLayoutFilename(FName SurfaceId);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static void ReloadDefaultLayout(FName SurfaceId);

	/** The change counter every surface's data carries. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static int64 GetRevision();

	/** The full traceback of the last script action on Key that raised; its edits were cancelled. Empty after one that did not raise. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetLastActionTraceback(FName SurfaceId, const FString& Key);

	/** How many times the surface's provider built a data model for Key: what per-key invalidation saves. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static int32 GetDataModelBuildCount(FName SurfaceId, const FString& Key);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static bool CanReadResource(const FString& Uri);

	/** An MCP resource of the editor ({uri, mimeType, text}) as JSON; empty with OutError set when it cannot be read or the A2UIEditorMCP plugin is not loaded. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString ReadResource(const FString& Uri, FString& OutError);

	/** Whether the editor lists the uri among its MCP resources. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static bool IsResourceListed(const FString& Uri);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString GetClipboardText();

	/**
	 * Switches A2UI's copy and paste to an empty in-memory clipboard, or back to the system's. A test turns it on
	 * because a headless editor has no system clipboard, and turns it off when done, even when it fails.
	 */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static void SetUseTestClipboard(bool bUseTestClipboard);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static bool IsSlateRunning();

	/** Clears the editor's undo history, so a test's first undo is its own edit. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static void ResetTransactions(const FString& Reason);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static bool Undo();

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static bool Redo();
};

/**
 * A surface widget held for a script: builds a layout over a data model given as JSON and reports what was built,
 * which widgets stayed, what is visible and what an action dispatched. The widgets handed out stay alive with the
 * harness, so their identities never collide.
 */
UCLASS(Transient)
class A2UIEDITOR_API UA2UISurfaceHarness : public UObject
{
	GENERATED_BODY()

public:
	/** A harness drawing with the basic catalog plus the surface's own components; null when Slate is not running. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static UA2UISurfaceHarness* Create(FName SurfaceId);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	bool HasComponentType(FName ComponentType) const;

	/** A new layout (a JSON component array) and data model (a JSON object); false when either does not parse. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	bool SetSurface(const FString& ComponentsJson, const FString& DataModelJson);

	/** A new data model for the same layout; false when it does not parse. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	bool SetDataModel(const FString& DataModelJson);

	/** How many times a component was built, across template items. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	int32 CountBuilt(const FString& ComponentId) const;

	/** The identity of the widget built for a component in a scope, 0 when none; equal identities mean the same widget. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	int64 FindBuilt(const FString& ComponentId, const FString& ScopePath);

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	FString GetBuiltWidgetType(const FString& ComponentId, const FString& ScopePath) const;

	/** The typeface and size of a built text block; false when the component is not one. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	bool GetBuiltTextFont(const FString& ComponentId, const FString& ScopePath, FString& OutTypeface, float& OutSize) const;

	/** Whether a built widget is visible once its bound attributes are brought up to date. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	bool IsBuiltVisible(const FString& ComponentId, const FString& ScopePath) const;

	/** Writes a JSON value into the data model, as a two-way binding does. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	bool SetModelValue(const FString& AbsolutePath, const FString& ValueJson);

	/** Writes a JSON value as client state: a path under /ui is kept across refreshes. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	bool SetClientValue(const FString& AbsolutePath, const FString& ValueJson);

	/** The value at a model path, as {"value": ...}; {} when there is none. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	FString ResolveModel(const FString& AbsolutePath) const;

	/** Dispatches a component's action as a click would; Property may be a slash path into the component, such as items/0/action. What arrived is read back with the Get*Action functions. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	bool TriggerAction(const FString& ComponentId, const FString& ScopePath, const FString& Property = TEXT("action"));

	UFUNCTION(BlueprintCallable, Category = "A2UI")
	FString GetLastActionName() const;

	/** The last dispatched action's resolved context as JSON; empty when none was dispatched. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	FString GetLastActionContext() const;

	/**
	 * Drags one built widget to another with the pointer, through Slate's own hit testing, drag detection and drop, in a
	 * window the harness opens on first use: a press on the first widget's centre, a pull, a move to the target and a
	 * release. The target is the tree row that holds the second widget, or that widget when no tree row does;
	 * TargetHeight is where on the target the pointer is let go, 0 at its top and 1 at its bottom. False when no drag
	 * started. The last action is forgotten first, so the Get*Action functions tell what the drop dispatched. With a
	 * ScreenshotName, a picture is saved while the pointer is over the target: see FA2UIPointerTestWindow::SaveScreenshot.
	 */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	bool DragBuilt(const FString& ComponentId, const FString& ScopePath, const FString& TargetComponentId, const FString& TargetScopePath, float TargetHeight = 0.5f, const FString& ScreenshotName = TEXT(""));

	/** The tooltip of the row DragBuilt last dragged, as it stood over the target before the release; empty when no row was dragged. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	FString GetLastDragTooltip() const;

	/** Whether the target of the last DragBuilt offered to take the row. */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	bool WasLastDropOffered() const;

private:
	TSharedPtr<SWidget> FindBuiltWidget(const FString& ComponentId, const FString& ScopePath) const;

	TSharedPtr<UE::A2UI::FA2UICatalog> Catalog;
	TSharedPtr<UE::A2UI::SA2UISurface> Surface;
	TArray<TSharedPtr<SWidget>> HandedOutWidgets;
	FString LastActionName;
	TSharedPtr<FJsonObject> LastActionContext;
	TSharedPtr<UE::A2UI::FA2UIPointerTestWindow> PointerWindow;
	FString LastDragTooltip;
	bool bLastDropOffered = false;
};
