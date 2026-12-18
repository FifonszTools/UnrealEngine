// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Logging/LogMacros.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/ValueOrError.h"
#include "Textures/SlateIcon.h"
#include "UObject/NameTypes.h"

class FJsonObject;
class FJsonValue;

DECLARE_LOG_CATEGORY_EXTERN(LogA2UIEditor, Log, All);

namespace UE::A2UI
{

class FA2UICatalog;
class IA2UISurfaceProvider;

inline constexpr TCHAR MimeType[] = TEXT("application/a2ui+json");
inline constexpr TCHAR ProtocolVersion[] = TEXT("v0.9.1");
inline constexpr TCHAR CatalogId[] = TEXT("https://a2ui.org/specification/v0_9/catalogs/basic/catalog.json");
inline constexpr TCHAR DefaultLayoutTarget[] = TEXT("*");
inline constexpr TCHAR RunPythonActionName[] = TEXT("run_python");
/** One of the two actions a renderer handles itself: its context carries the provider's key field, and the window shows that key. */
inline constexpr TCHAR ShowActionName[] = TEXT("show");

/** The other action a renderer handles itself: it closes the surface's window. */
inline constexpr TCHAR CloseActionName[] = TEXT("close");

DECLARE_MULTICAST_DELEGATE_OneParam(FOnSurfaceProviderRegistered, const TSharedRef<IA2UISurfaceProvider>& /*Provider*/);
DECLARE_MULTICAST_DELEGATE_OneParam(FOnSurfaceProviderUnregistered, FName /*SurfaceId*/);

A2UIEDITOR_API void RegisterSurfaceProvider(const TSharedRef<IA2UISurfaceProvider>& Provider);
A2UIEDITOR_API void UnregisterSurfaceProvider(FName SurfaceId);
A2UIEDITOR_API TSharedPtr<IA2UISurfaceProvider> FindSurfaceProvider(FName SurfaceId);
A2UIEDITOR_API TArray<TSharedRef<IA2UISurfaceProvider>> GetSurfaceProviders();
A2UIEDITOR_API FOnSurfaceProviderRegistered& OnSurfaceProviderRegistered();
A2UIEDITOR_API FOnSurfaceProviderUnregistered& OnSurfaceProviderUnregistered();

/** A change counter: it moves on every data change and layout publish. Cached data models are staled per key, not by it. */
A2UIEDITOR_API uint64 GetModelRevision();
A2UIEDITOR_API void BumpModelRevision();
A2UIEDITOR_API FSimpleMulticastDelegate& OnSurfaceLayoutChanged();
A2UIEDITOR_API FSimpleMulticastDelegate& OnSurfaceDataChanged();
/** Stales every cached data model, moves the revision and tells every open surface to refresh. */
A2UIEDITOR_API void NotifySurfaceDataChanged();

/**
 * Stales only the cached data models built for one of Keys or depending on one of them (IA2UISurfaceProvider::GetDependencies),
 * moves the revision and tells every open surface to refresh: a surface whose model is still cached gets it back
 * unchanged, so its provider does not run again. Keys compare without case.
 */
A2UIEDITOR_API void NotifyKeysChanged(const TArray<FString>& Keys);

/** The keys of SurfaceId with a data model in the cache: the subjects surfaces have shown. */
A2UIEDITOR_API void GetCachedKeys(FName SurfaceId, TArray<FString>& OutKeys);

/** The problems of a components array (missing ids or types, duplicate ids, no root, unknown references, cycles), one per line; empty when it is a layout. */
A2UIEDITOR_API FString ValidateLayoutComponents(const TArray<TSharedPtr<FJsonValue>>& Components);

/** How many times the provider of SurfaceId built a data model for Key since the editor started; for tests. */
A2UIEDITOR_API int32 GetDataModelBuildCount(FName SurfaceId, const FString& Key);

/**
 * An action the editor runs itself, in place of a script, when a layout names it: it gets the surface, the key and the
 * resolved context, and answers the message to show (empty when it went through). It makes its own undo scope.
 */
using FA2UINativeAction = TFunction<FString(const IA2UISurfaceProvider& Provider, const FString& Key, const FJsonObject& Context)>;

/** Registers a native action by name for every surface; the last registration wins. */
A2UIEDITOR_API void RegisterNativeAction(const FString& Name, FA2UINativeAction Action);
A2UIEDITOR_API void UnregisterNativeAction(const FString& Name);
A2UIEDITOR_API bool IsNativeAction(const FString& Name);

/**
 * Runs Action, a script action of the surface, as one undo step on Key: Action answers false when the script failed,
 * and the scope then puts back what it can of what the script changed (a Verse class scope: every class the script
 * edited; edits outside what the scope tracks stay, in the action's transaction).
 */
using FA2UIActionScope = TFunction<void(const FString& Key, const FText& Description, TFunctionRef<bool()> Action)>;

/** Registers an action scope a surface manifest can name with "actionScope"; the last registration wins. */
A2UIEDITOR_API void RegisterActionScope(FName ScopeId, FA2UIActionScope Scope);
A2UIEDITOR_API void UnregisterActionScope(FName ScopeId);
A2UIEDITOR_API const FA2UIActionScope* FindActionScope(FName ScopeId);

/** The full Python traceback of the last script action on Key that raised; empty after one that did not. */
A2UIEDITOR_API FString GetLastActionTraceback(FName SurfaceId, const FString& Key);

/**
 * What the MCP module lends the editor while it is loaded, so the Python test harness can call the tools and read the
 * resources as an MCP client would. Unset while that module is not loaded.
 */
struct FA2UIProtocolBridge
{
	TFunction<FString(const FString& ToolName, const FString& ParamsJson)> RunTool;
	TFunction<bool(const FString& Uri)> CanReadResource;
	/** The resource as JSON, or the error. */
	TFunction<TValueOrError<FString, FString>(const FString& Uri)> ReadResource;
	TFunction<bool(const FString& Uri)> IsResourceListed;
};

A2UIEDITOR_API void SetProtocolBridge(TSharedPtr<const FA2UIProtocolBridge> Bridge);
A2UIEDITOR_API TSharedPtr<const FA2UIProtocolBridge> GetProtocolBridge();

/** a2ui://<surface id>: the default layout's template resource. */
A2UIEDITOR_API FString GetTemplateUri(FName SurfaceId);
/** a2ui://<surface id>/authoring: the provider's authoring guide. */
A2UIEDITOR_API FString GetAuthoringUri(FName SurfaceId);
/** a2ui://<surface id>/data: the uri the data model is embedded under in a tool result. */
A2UIEDITOR_API FString GetDataUri(FName SurfaceId);

A2UIEDITOR_API FString GetTemplateText(const IA2UISurfaceProvider& Provider);
A2UIEDITOR_API void ReloadDefaultLayout(const IA2UISurfaceProvider& Provider);
A2UIEDITOR_API FString GetSurfaceTemplateUri(const IA2UISurfaceProvider& Provider, const FString& Key);
/** Publishes a layout for a key, or for every key with none when Key is "*"; an empty or null list restores the default. Returns the problems, empty when accepted. */
A2UIEDITOR_API FString SetCustomSurfaceComponents(const IA2UISurfaceProvider& Provider, const FString& Key, const TSharedPtr<FJsonValue>& Components, const TArray<FString>& ValuePaths);
A2UIEDITOR_API void GetCustomValuePaths(const IA2UISurfaceProvider& Provider, const FString& Key, TArray<FString>& OutValuePaths);
A2UIEDITOR_API void GetSurfaceComponents(const IA2UISurfaceProvider& Provider, const FString& Key, TArray<TSharedPtr<FJsonValue>>& OutComponents);
A2UIEDITOR_API FString GetPersistedSurfaceDirectory(FName SurfaceId);
A2UIEDITOR_API FString GetPersistedSurfaceFilename(const FString& Directory, const FString& Key);
A2UIEDITOR_API void LoadPersistedSurfaces(const IA2UISurfaceProvider& Provider, const FString& Directory);
A2UIEDITOR_API bool ReadSurfaceTemplate(const FString& Uri, FString& OutTemplateText);
A2UIEDITOR_API void GetSurfaceTemplateUris(TArray<FString>& OutUris);

A2UIEDITOR_API void RunOnGameThread(TFunction<void()>&& Work);

/** The provider's data model for a key, cached until NotifyKeysChanged stales it, with the message and newFieldName of the answered action stamped in. */
A2UIEDITOR_API TValueOrError<TSharedRef<FJsonObject>, FString> BuildSurfaceDataModel(const IA2UISurfaceProvider& Provider, const FString& Key, const FString& Message, const FString& NewFieldName = FString());

/**
 * Runs a surface action: a native action by its name, or run_python's script inside the provider's action scope.
 * False when the name or script is unknown. The message and the script's newFieldName come back.
 */
A2UIEDITOR_API bool RunSurfaceAction(const IA2UISurfaceProvider& Provider, const FString& Name, const FJsonObject& Context, FString& OutMessage, FString& OutNewFieldName);

/** The python data-model function: runs the named script of whichever provider has it and answers its result["value"]. */
A2UIEDITOR_API TSharedPtr<FJsonValue> EvaluatePythonFunction(const FJsonObject& Arguments);

/**
 * Runs a Python script with Context as its `context` dict and answers its `result` (an exception becomes {"error",
 * "traceback"}). OutMessage carries the result's message or, when Python itself failed, the last error line. Answers
 * null with a message when Python is not available: the editor runs without the Python plugin.
 */
A2UIEDITOR_API TSharedPtr<FJsonObject> RunPythonScript(const FString& ScriptPath, const FJsonObject& Context, FString& OutMessage);

/** An icon for a brush name found in any registered style, else Fallback. */
A2UIEDITOR_API FSlateIcon FindSlateIcon(const FString& BrushName, const FSlateIcon& Fallback);

/**
 * Adds the editor-side components to a renderer catalog: ToolMenuEntry {menu, section, entry, style, icon} draws a registered
 * toolbar entry as the editor's own toolbar does, live icon and tooltip included, in a slim toolbar of the given style
 * ("AssetEditorToolbar" for the asset editors' look) or in the source toolbar's own when style is absent, with icon in place of the
 * entry's own; MeshViewport {asset, materials,
 * stats, toolbar, height} orbits a static or skeletal mesh in the advanced preview scene, dressed with material instances
 * built from the bound materials list, with its asset editor's statistics overlay unless stats is false, and with
 * the Static Mesh Editor's viewport toolbar or, when toolbar is "material", the Material Editor's or, when toolbar is
 * "skeletalMesh", the Skeletal Mesh Editor's. Also installs the
 * builders a ToolBar's {menu, section, entry} items and a MenuBar's {toolMenu} menus are drawn with, the latter
 * with the main frame's and the level editor's command lists, so the editor's own menus such as
 * MainFrame.MainMenu.Help work as they do in an asset editor, minus the orphaned tab spawners the Window menu
 * appends unless the menu says orphanTabs.
 */
A2UIEDITOR_API void RegisterEditorComponents(FA2UICatalog& Catalog);

} // namespace UE::A2UI
