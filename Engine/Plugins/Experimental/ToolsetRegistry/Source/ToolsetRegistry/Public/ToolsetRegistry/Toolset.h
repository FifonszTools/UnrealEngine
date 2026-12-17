// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Future.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Regex.h"
#include "Templates/SharedPointer.h"
#include "Templates/ValueOrError.h"
#include "UObject/NameTypes.h"

#include "ToolsetRegistry/ToolCallContext.h"
#include "ToolsetRegistry/ToolNameKeyFuncs.h"
#include "ToolsetRegistry/ToolsetJsonSchema.h"

#define UE_API TOOLSETREGISTRY_API

struct FToolsetManifestEntry;

namespace UE::ToolsetRegistry
{
	/// Base class for toolsets.
	class FToolset
	{
	public:
		UE_API FToolset();
		UE_API virtual ~FToolset();

		/// Executes a tool with the given name and JSON input.
		///
		/// @param ToolName Name of the tool to execute.
		/// @param JsonInput JSON argument(s) for the tool.
		/// @param Context Optional per-call context handed to the toolset.
		///
		/// @returns A future with the JSON output or an error string if it failed.
		UE_API TFuture<TValueOrError<FString, FString>> ExecuteTool(
			const FString& ToolName, const FString& JsonInput, FToolCallContext Context = {});

		/// Get the schema for the enabled tools in this toolset.
		/// Returns an empty schema if the toolset is disabled or has no enabled tools.
		UE_API FToolsetJsonSchema GetJsonSchema() const;

		/// Returns the name of the toolset
		virtual FString GetToolsetName() const = 0;

		/// Returns the version of the toolset
		virtual FString GetToolsetVersion() const = 0;

		/// Returns a description of what this toolset does and when it should be used.
		virtual FString GetToolsetDescription() const = 0;

		/// Whether this handler still refers to live backing state. An invalid handler is left
		/// out of Find() and of the generated schemas, and the next RegisterToolset under its
		/// name replaces it instead of being refused as a duplicate - so, unlike disabling a
		/// toolset, going invalid releases the registered name. The entry itself is not pruned:
		/// an invalid handler stays registered, and so stays referenced by the registry, until
		/// a replacement takes its place.
		virtual bool IsValid() const
		{
			return true;
		}

		/// Whether this toolset's tools answer a call that no host attributed to itself.
		/// True for most: a tool that acts on the editor does not care who asked.
		///
		/// False for a toolset whose every answer is drawn from the dispatching host's own
		/// state, reached through the id of the tool call that invoked it. A consumer that
		/// serves callers from outside that host - the editor's MCP server, whose clients
		/// dispatch unattributed calls - leaves such a toolset out of what it offers, since
		/// every tool in it could only refuse.
		virtual bool AnswersUnattributedCalls() const
		{
			return true;
		}

		/**
		 * Return true when tool names use exact case. Calls must use a name in the current schema.
		 * Publish a new schema object when the catalog changes so the registry can apply the filters again.
		 */
		virtual bool AllowsCaseDistinctToolNames() const
		{
			return false;
		}

		/// Returns true if the toolset is enabled.
		UE_API bool IsEnabled() const;

		/// Enable or disable the toolset.
		UE_API void SetEnabled(bool bInEnabled);

		/// Set the block and allow filter patterns. Patterns enclosed in forward slashes
		/// (e.g., /^Fake.*/) are treated as regular expressions. All other patterns are matched
		/// as case-insensitive substrings. Block always takes precedence over the allow-list.
		/// Patterns that match the toolset name control whether the toolset itself is enabled.
		/// Patterns that don't match the toolset name are applied as per-tool filters.
		/// Passing empty arrays for both clears all filters.
		UE_API void SetNameFilters(
			const TArray<FString>& BlockPatterns, const TArray<FString>& AllowPatterns);

		/// Returns true if the given tool passes the per-tool block/allow filters.
		/// Tool name should be the fully-qualified tool name (e.g., "ToolsetName.ToolName").
		UE_API bool IsToolEnabled(const FString& FullToolName) const;

		/// Returns full names from the toolset schema without registry filters or enabled-state checks. Overrides can also return names that a permission provider hides.
		UE_API virtual TArray<FString> ListToolNames() const;

		/// Checks ownership of a full name with exact case for discovery. Overrides retain ownership of names that permissions hide.
		UE_API virtual bool HasRegisteredToolName(const FString& FullToolName) const;

	protected:
		/// Executes a tool by name. Called by ExecuteTool() after enable checks pass.
		virtual TFuture<TValueOrError<FString, FString>> ExecuteToolInternal(
			const FString& ToolName, const FString& JsonInput, FToolCallContext Context) = 0;

		/// Get the schema for all tools in the toolset, before any filtering.
		/// Consumers cache by object identity, so publish a new schema object when its contents change.
		virtual FToolsetJsonSchema GetJsonSchemaInternal() const = 0;

		/// Returns the baked manifest entry for this toolset, or null if the toolset isn't manifest-driven.
		/// A toolset registered in place of another one it forwards calls to must return the other's
		/// entry (see GetManifestEntryOf).
		virtual const FToolsetManifestEntry* GetManifestEntry() const { return nullptr; }

		/// Returns Other's manifest entry, for a toolset that forwards to Other.
		static const FToolsetManifestEntry* GetManifestEntryOf(const FToolset& Other)
		{
			return Other.GetManifestEntry();
		}

	private:
		friend class FToolsetRegistry;

		FString ResolveRegisteredToolName(const FString& RequestedName);
		void RefreshNameFilters(const FToolsetJsonSchema& Schema) const;

		TWeakPtr<FJsonObject> RegisteredToolNameSchema;
		TMap<FString, FString> RegisteredToolNames;
		TArray<FRegexPattern> CompiledBlockPatterns;
		TArray<FRegexPattern> CompiledAllowPatterns;
		mutable TSharedPtr<FJsonObject> FilteredSchemaSource;
		mutable FToolsetJsonSchema CachedFilteredSchema;
		mutable bool bFiltersApplied = false;
		mutable bool bEnabledByFilters = true;

		/// Whether this toolset has been explicitly enabled or disabled via SetEnabled().
		bool bEnabled = true;

		/// Full names of disabled tools, folded to lowercase when case-distinct names are not allowed.
		mutable TSet<FString, FCaseSensitiveToolNameKeyFuncs> DisabledTools;
		mutable TSet<FString, FCaseSensitiveToolNameKeyFuncs> AdvertisedToolNames;
	};

}

#undef UE_API
