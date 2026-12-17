// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Misc/NotNull.h"
#include "Misc/Variant.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/ScriptInterface.h"
#include "UObject/WeakInterfacePtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "ToolsetRegistry/ToolAccessMode.h"
#include "ToolsetRegistry/Toolset.h"
#include "ToolsetRegistry/ToolsetJsonConverter.h"
#include "ToolsetRegistry/ToolsetPermissionProvider.h"

#define UE_API TOOLSETREGISTRY_API

class FJsonObject;
class FToolsetRegistryModule;
class UClass;
class UObject;

namespace UE::ToolsetRegistry
{

	class IToolCallRecorder;
	struct FToolsetRegistryTestFactory;

	// What happened to the toolsets an OnToolsetRegistryChanged broadcast names. Each broadcast reports one kind.
	// A toolset replaced under its name is reported as Unregistered for the old one, then Registered for the new one.
	enum class EToolsetRegistryChange : uint8
	{
		// The toolsets joined the registry.
		Registered,
		// The toolsets left the registry.
		Unregistered,
		// The toolsets stay registered but expose different tools, or different definitions for them, such as after
		// a name filter or permission change.
		ToolsChanged,
	};

	// Descriptor for a tool within a toolset.
	struct FToolDescriptor
	{
		FString ToolsetName;
		FString ToolName;

		UE_API static FString MakeQualifiedName(FStringView ToolsetName, FStringView ToolName);

		UE_API static TValueOrError<FToolDescriptor, FString> FromString(
			const FString& ToolsetAndToolName, bool LogErrors = false);
	};

	// Whether the cook bakes a manifest for the toolset classes registered in a registry. A cooked build can only
	// build a class's toolset from that manifest.
	enum class EToolsetManifestBaking : uint8
	{
		// The cook bakes no manifest for the toolset classes registered only in this registry.
		None,
		// The cook bakes a manifest for the toolset classes registered in this registry, as it does for the shared one.
		Baked,
	};

	// Registry for AI toolsets. It registers, unregisters, finds, and executes tools from toolsets.
	// Production code can use FToolsetRegistry::Get() or Create().
	// UToolsetRegistrySubsystem exposes the process-wide registry for backward compatibility.
	// Tests use FToolsetRegistryTestFactory::CreateForTesting().
	class FToolsetRegistry {
	public:
		UE_API ~FToolsetRegistry();

		// Returns the shared registry, owned by the ToolsetRegistry module: the one that UToolsetRegistry, the
		// editor's MCP server and AI assistant list and call. Registries made with Create() are separate from it.
		// Returns nullptr if the ToolsetRegistry module is not loaded (e.g. cooked builds or shutdown-late code
		// paths). Callers that previously checked UToolsetRegistrySubsystem availability should null-check this
		// pointer instead.
		UE_API static FToolsetRegistry* Get();

		// Makes a registry of its own, for toolsets that only its owner lists and calls. Their tools still use the
		// shared registry's converters and permission providers, and its name filters are not applied again when
		// those providers change what they hide. Pass EToolsetManifestBaking::Baked when a cooked build must build
		// the toolset classes registered in it.
		UE_API static TSharedRef<FToolsetRegistry> Create(
			EToolsetManifestBaking ManifestBaking = EToolsetManifestBaking::None);

		// Add a pattern to the block-list. Any toolset or tool whose name matches the pattern
		// will be treated as non-existent. Patterns enclosed in forward slashes
		// (e.g., /^Fake.*/) are treated as regular expressions. All other patterns are matched
		// as case-insensitive substrings.
		// Block always takes precedence over the allow-list.
		UE_API void AddBlockedName(const FString& Name);

		// Remove a pattern from the block-list. No-op if the pattern is not present.
		UE_API void RemoveBlockedName(const FString& Name);

		// Returns the current block-list patterns.
		UE_API const TArray<FString>& GetBlockedNames() const;

		// Add a pattern to the allow-list. Any toolset or tool whose name does not match these
		// patterns will be treated as non-existent. Patterns enclosed in forward slashes
		// (e.g., /^Fake.*/) are treated as regular expressions. All other patterns are matched
		// as case-insensitive substrings.
		// Block always takes precedence over the allow-list.
		UE_API void AddAllowedName(const FString& Name);

		// Remove a pattern from the allow-list. No-op if the pattern is not present.
		UE_API void RemoveAllowedName(const FString& Name);

		// Returns the current allow-list patterns.
		UE_API const TArray<FString>& GetAllowedNames() const;

		// Register a toolset handler. Returns true if registration was successful.
		UE_API bool RegisterToolset(TSharedPtr<FToolset> ToolsetHandler);

		// Unregister a toolset handler. Returns true if unregistration was successful.
		UE_API bool UnregisterToolset(TSharedPtr<FToolset> ToolsetHandler);

		// Builds the toolset of a class implementing IToolsetProvider and registers it. Returns false, having logged
		// why, when the class is not a usable toolset, has no tools, or its toolset name is already registered.
		UE_API bool RegisterToolsetClass(TNotNull<UClass*> ToolsetClass);

		// Unregisters the toolset of ToolsetClass. Returns false when it is not registered.
		UE_API bool UnregisterToolsetClass(TNotNull<UClass*> ToolsetClass);

		// Register a toolset handler and record it as belonging to PluginName
		UE_API bool RegisterToolsetForPlugin(
			FName PluginName, TSharedPtr<FToolset> ToolsetHandler);

		// Unregister every toolset that was previously registered for PluginName
		UE_API void UnregisterToolsetsForPlugin(FName PluginName);

		// Find a registered toolset handler by name, and optionally log errors.
		UE_API TSharedPtr<FToolset> Find(
			const FString& ToolsetName, bool LogErrors = false, FString* ErrorMessage = nullptr);

		/**
		 * Looks up name ownership for enabled and disabled toolsets. Find only returns enabled toolsets.
		 * @param ToolsetName Name to look up without regard to case.
		 * @return The valid registered toolset, or null if no such toolset exists.
		 */
		UE_API TSharedPtr<FToolset> FindRegistered(const FString& ToolsetName) const;

		/**
		 * Finds the annotations a tool publishes in its toolset's schema, such as accessMode.
		 *
		 * @param ToolName Fully-qualified "ToolsetName.ToolName" of the tool. Uses case-insensitive lookup for local tools and exact names for external tools.
		 * @return The tool's annotations object, or null when the name does not resolve to an
		 *   enabled tool of a registered toolset or the tool publishes no annotations.
		 */
		UE_API TSharedPtr<const FJsonObject> FindToolAnnotations(const FString& ToolName);

		/**
		 * Finds the access mode a tool declares in its annotations.
		 *
		 * @param ToolName Fully-qualified "ToolsetName.ToolName" of the tool, resolved as
		 *   FindToolAnnotations resolves it.
		 * @return The annotations' accessMode. Execute when FindToolAnnotations finds no
		 *   annotations, or when they declare no access mode or one the registry does not
		 *   recognize.
		 */
		UE_API EToolAccessMode FindToolAccessMode(const FString& ToolName);

		/// Execute a tool from a registered toolset handler.
		///
		/// @param ToolName Fully-qualified "ToolsetName.ToolName" of the tool to execute.
		/// @param JsonInput JSON object of the tool's input parameters.
		/// @param Context Optional per-call context handed to the owning toolset.
		/// @returns A future holding the tool's JSON result, or an error string if the tool could
		///   not be executed (for example, no such tool) or reported a failure.
		UE_API TFuture<TValueOrError<FString, FString>> ExecuteTool(
			const FString& ToolName, const FString& JsonInput, FToolCallContext Context = {});

		/// Execute a tool from a registered toolset handler.
		///
		/// @param ToolDescriptor Toolset and tool names of the tool to execute.
		/// @param JsonInput JSON object of the tool's input parameters.
		/// @param Context Optional per-call context handed to the owning toolset.
		/// @returns A future holding the tool's JSON result, or an error string if the tool could
		///   not be executed (for example, no such tool) or reported a failure.
		UE_API TFuture<TValueOrError<FString, FString>> ExecuteTool(
			const FToolDescriptor& ToolDescriptor, const FString& JsonInput,
			FToolCallContext Context = {});

		// Iterate all registered toolsets.
		UE_API void ForEachToolset(
			TFunctionRef<void(const FString& Name, const FToolset& Toolset)> Callback) const;


		// The schemas of all registered toolsets, omitting any toolset that describes nothing at all.
		// A toolset that describes itself but declares no tools is still included, so a caller that
		// cares about tools should check ListToolNames rather than assume a non-empty schema has any.
		// Use ToJsonArrayString for a transport that needs the whole set as text.
		UE_API TArray<FToolsetJsonSchema> GetToolsetJsonSchemas() const;
		
		// Delegate broadcast when toolsets are registered, unregistered, or change the tools they expose.
		DECLARE_MULTICAST_DELEGATE_TwoParams(
			FOnToolsetRegistryChanged, EToolsetRegistryChange /*Change*/, TConstArrayView<FString> /*ToolsetNames*/);

		// Get the delegate for toolset registry changes. Only the registry broadcasts it.
		FOnToolsetRegistryChanged::RegistrationType& OnToolsetRegistryChanged()
		{
			return OnToolsetRegistryChangedDelegate;
		}

		// Refreshes a registered toolset whose tools, or their definitions, changed without the registry changing it:
		// reapplies the name filters and broadcasts ToolsChanged. Does nothing for a toolset that is not registered here.
		UE_API void RefreshToolset(const TSharedRef<FToolset>& Toolset);

		// Delegate that listeners bind to add their own model instructions.
		DECLARE_MULTICAST_DELEGATE_OneParam(FOnGatherInstructions, TArray<FString>& /*OutInstructions*/);

		// Get the delegate that gathers model instructions.
		FOnGatherInstructions& OnGatherInstructions()
		{
			return OnGatherInstructionsDelegate;
		}

		// Returns the model instructions that every OnGatherInstructions listener adds.
		UE_API TArray<FString> GatherInstructions() const;

		// Register a custom JSON converter. AcceptedObjectClass is the class of object references the converter accepts,
		// null for a converter of other property types. Returns true if registration was successful.
		UE_API bool RegisterConverter(TSharedPtr<FToolsetJsonConverter> JsonConverter, const UClass* AcceptedObjectClass = nullptr);

		// Unregister a custom JSON converter. Returns true if unregistration was successful.
		UE_API bool UnregisterConverter(TSharedPtr<FToolsetJsonConverter> JsonConverter);

		// Returns the converter that handles the property. When several accept it, the one registered for the most
		// derived object class wins, so a converter for a subclass takes a field from a converter for its base.
		// Equal or unrelated classes keep registration order.
		UE_API TSharedPtr<FToolsetJsonConverter> GetConverterForProperty(
			TNotNull<const FProperty*> Property);

		// Register a permission provider for toolsets to consult. The caller must keep the provider alive,
		// and must unregister it before letting it go (Garbage Collected providers are only dropped lazily).
		// Returns false if null or already registered.
		UE_API bool RegisterToolsetPermissionProvider(const TScriptInterface<IToolsetPermissionProvider>& Provider);

		// Unregister a previously registered permission provider. Returns false if it wasn't found.
		UE_API bool UnregisterToolsetPermissionProvider(const TScriptInterface<IToolsetPermissionProvider>& Provider);

		// Returns every live registered permission provider.
		UE_API TArray<TScriptInterface<IToolsetPermissionProvider>> GetToolsetPermissionProviders() const;

		/**
		 * Installs the recorder that hosts record agent tool calls' changes through, replacing
		 * any installed one. The editor installs its agent undo service here.
		 *
		 * @param Recorder Recorder to install, or null to remove the installed one.
		 */
		UE_API void SetToolCallRecorder(TSharedPtr<IToolCallRecorder> Recorder);

		/**
		 * @return The installed recorder, or null when none is installed, as outside the editor.
		 */
		UE_API TSharedPtr<IToolCallRecorder> GetToolCallRecorder() const;

	private:
		UE_API FToolsetRegistry();

		// Calls SetNameFilters on every registered toolset, then broadcasts OnToolsetRegistryChanged.
		// Called after any change to BlockedNames or AllowedNames, or to permission providers.
		void ApplyFiltersToAllToolsets();

		// Retire the toolset who are behing unloaded
		void OnCleanupUnloadingObjects(TArrayView<UObject*> UnloadingObjects);

		// Live coding replaces a class whose reflected layout changed, leaving any toolset built
		// on the old class permanently invalid. Rebuilds those from their replacement classes.
		void OnReloadReinstancingComplete();

		// Keyed old to new, as IReload reports them. Only toolsets that are registered and have
		// gone invalid are rebuilt; a replaced class nobody registered stays unregistered.
		void ReplaceReinstancedToolsets(const TMap<UClass*, UClass*>& ReinstancedClasses);

		// Cleanup permission providers that were garbage collected without being unregistered.
		// Returns whether any were dropped.
		bool CleanupGarbageCollectedPermissionProviders();

		// Removes this registry's binding from the provider's OnPermissionsChanged even if already
		// marked for GC.
		void UnbindPermissionProvider(const TWeakInterfacePtr<IToolsetPermissionProvider>& Provider);

		friend struct FToolsetRegistryTestFactory;
		friend class ::FToolsetRegistryModule;

		// Baked for the shared registry.
		EToolsetManifestBaking ManifestBaking = EToolsetManifestBaking::None;

		// Block-list pattern strings.
		TArray<FString> BlockedNames;

		// Allow-list pattern strings.
		TArray<FString> AllowedNames;

		// The set of registered toolset handlers.
		TMap<FString, TSharedPtr<FToolset>> ToolsetHandlers;

		// Tracks which toolset names were registered for each plugin via
		// RegisterToolsetForPlugin. Used by UnregisterToolsetsForPlugin to undo a plugin's
		// registrations without the caller tracking names.
		TMap<FName, TArray<FString>> PluginToRegisteredToolsets;

		struct FRegisteredConverter
		{
			TSharedPtr<FToolsetJsonConverter> Converter;
			// The class of object references the converter accepts, null for a converter of other property types.
			TWeakObjectPtr<const UClass> AcceptedObjectClass;
		};

		// The index of the converter registered under Name, INDEX_NONE when there is none.
		int32 IndexOfConverter(const FString& Name) const;

		// The registered converters, in registration order.
		TArray<FRegisteredConverter> JsonConverters;

		// The set of registered permission providers.
		TArray<TWeakInterfacePtr<IToolsetPermissionProvider>> PermissionProviders;

		// Callbacks to be called when the toolset registry changes.
		FOnToolsetRegistryChanged OnToolsetRegistryChangedDelegate;

		// Callbacks that add model instructions.
		FOnGatherInstructions OnGatherInstructionsDelegate;

		// Recorder hosts record agent tool calls' changes through; null when none is installed.
		TSharedPtr<IToolCallRecorder> ToolCallRecorder;
	};

	// Stateless forwarder that dispatches every call to FToolsetRegistry::Get()
	// Needed for backwards compatibility since UToolsetRegistrySubsystem used to expose FToolsetRegistry by value as a public variable
	//
	// New code should prefer calling FToolsetRegistry::Get() directly; this wrapper
	// exists to keep existing Subsystem->ToolsetRegistry.Method() call sites compiling.
	struct FToolsetRegistrySingletonHandle
	{
		// Implicit conversion so existing call sites that bind the subsystem field to a
		// local FToolsetRegistry& keep compiling
		operator FToolsetRegistry&() const { return *FToolsetRegistry::Get(); }

		void AddBlockedName(const FString& Name) const { FToolsetRegistry::Get()->AddBlockedName(Name); }
		void RemoveBlockedName(const FString& Name) const { FToolsetRegistry::Get()->RemoveBlockedName(Name); }
		const TArray<FString>& GetBlockedNames() const { return FToolsetRegistry::Get()->GetBlockedNames(); }
		void AddAllowedName(const FString& Name) const { FToolsetRegistry::Get()->AddAllowedName(Name); }
		void RemoveAllowedName(const FString& Name) const { FToolsetRegistry::Get()->RemoveAllowedName(Name); }
		const TArray<FString>& GetAllowedNames() const { return FToolsetRegistry::Get()->GetAllowedNames(); }
		bool RegisterToolset(TSharedPtr<FToolset> ToolsetHandler) const { return FToolsetRegistry::Get()->RegisterToolset(ToolsetHandler); }
		bool UnregisterToolset(TSharedPtr<FToolset> ToolsetHandler) const { return FToolsetRegistry::Get()->UnregisterToolset(ToolsetHandler); }
		bool RegisterToolsetForPlugin(FName PluginName, TSharedPtr<FToolset> ToolsetHandler) const { return FToolsetRegistry::Get()->RegisterToolsetForPlugin(PluginName, ToolsetHandler); }
		void UnregisterToolsetsForPlugin(FName PluginName) const { FToolsetRegistry::Get()->UnregisterToolsetsForPlugin(PluginName); }
		TSharedPtr<FToolset> Find(const FString& ToolsetName, bool LogErrors = false, FString* ErrorMessage = nullptr) const { return FToolsetRegistry::Get()->Find(ToolsetName, LogErrors, ErrorMessage); }
		TFuture<TValueOrError<FString, FString>> ExecuteTool(const FString& ToolName, const FString& JsonInput, FToolCallContext Context = {}) const { return FToolsetRegistry::Get()->ExecuteTool(ToolName, JsonInput, MoveTemp(Context)); }
		TFuture<TValueOrError<FString, FString>> ExecuteTool(const FToolDescriptor& ToolDescriptor, const FString& JsonInput, FToolCallContext Context = {}) const { return FToolsetRegistry::Get()->ExecuteTool(ToolDescriptor, JsonInput, MoveTemp(Context)); }
		void ForEachToolset(TFunctionRef<void(const FString& Name, const FToolset& Toolset)> Callback) const { FToolsetRegistry::Get()->ForEachToolset(Callback); }
		TArray<FToolsetJsonSchema> GetToolsetJsonSchemas() const { return FToolsetRegistry::Get()->GetToolsetJsonSchemas(); }
		FToolsetRegistry::FOnToolsetRegistryChanged::RegistrationType& OnToolsetRegistryChanged() const { return FToolsetRegistry::Get()->OnToolsetRegistryChanged(); }
		void RefreshToolset(const TSharedRef<FToolset>& Toolset) const { FToolsetRegistry::Get()->RefreshToolset(Toolset); }
		bool RegisterConverter(TSharedPtr<FToolsetJsonConverter> JsonConverter, const UClass* AcceptedObjectClass = nullptr) const { return FToolsetRegistry::Get()->RegisterConverter(JsonConverter, AcceptedObjectClass); }
		bool UnregisterConverter(TSharedPtr<FToolsetJsonConverter> JsonConverter) const { return FToolsetRegistry::Get()->UnregisterConverter(JsonConverter); }
		TSharedPtr<FToolsetJsonConverter> GetConverterForProperty(TNotNull<const FProperty*> Property) const { return FToolsetRegistry::Get()->GetConverterForProperty(Property); }
	};

}

#undef UE_API
