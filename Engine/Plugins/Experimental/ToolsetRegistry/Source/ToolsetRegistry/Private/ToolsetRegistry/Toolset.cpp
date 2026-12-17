// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ToolsetRegistry/Toolset.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Internationalization/Regex.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#include "ToolsetRegistry/NamePatternFilter.h"

namespace UE::ToolsetRegistry
{
	static FToolsetJsonSchema FilterSchemaTools(const FToolsetJsonSchema& Schema, const FString& ToolsetName, TFunctionRef<bool(const FString&)> IsAllowed)
	{
		const TSharedPtr<FJsonObject>& Object = Schema.GetJsonObject();
		const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
		if (!Object.IsValid() || !Object->TryGetArrayField(TEXT("tools"), Tools))
		{
			return Schema;
		}

		TArray<TSharedPtr<FJsonValue>> FilteredTools;
		for (const TSharedPtr<FJsonValue>& ToolValue : *Tools)
		{
			TOptional<FString> ToolName = FToolsetJsonSchema::TryGetToolName(ToolValue);
			if (ToolName.IsSet() && !ToolName.GetValue().IsEmpty() && !ToolName.GetValue().Contains(TEXT(".")))
			{
				ToolName = ToolsetName + TEXT(".") + ToolName.GetValue();
			}
			if (!ToolName.IsSet() || IsAllowed(ToolName.GetValue()))
			{
				FilteredTools.Add(ToolValue);
			}
		}

		if (FilteredTools.Num() == Tools->Num())
		{
			return Schema;
		}

		if (FilteredTools.IsEmpty())
		{
			return FToolsetJsonSchema();
		}

		// Copy rather than mutate: the schema an implementer hands back may be one it keeps.
		TSharedRef<FJsonObject> FilteredObject = MakeShared<FJsonObject>(*Object);
		FilteredObject->SetArrayField(TEXT("tools"), FilteredTools);
		return FToolsetJsonSchema(FilteredObject);
	}

	FToolset::FToolset() = default;

	FToolset::~FToolset() = default;

	TFuture<TValueOrError<FString, FString>> FToolset::ExecuteTool(
		const FString& ToolName, const FString& JsonInput, FToolCallContext Context)
	{
		if (!IsEnabled())
		{
			return MakeFulfilledPromise<TValueOrError<FString, FString>>(
				MakeError(FString::Printf(TEXT("Toolset '%s' not found"), *GetToolsetName()))).GetFuture();
		}
		// IsEnabled refreshes the advertised names and filters together for case-distinct toolsets.
		const FString FullToolName = GetToolsetName() + TEXT(".") + ToolName;
		const bool bCaseDistinct = AllowsCaseDistinctToolNames();
		if (DisabledTools.Contains(bCaseDistinct ? FullToolName : FullToolName.ToLower()) || (bCaseDistinct && !AdvertisedToolNames.Contains(FullToolName)))
		{
			return MakeFulfilledPromise<TValueOrError<FString, FString>>(
				MakeError(FString::Printf(TEXT("Tool '%s' not found in toolset '%s'"), *ToolName, *GetToolsetName()))).GetFuture();
		}
		return ExecuteToolInternal(ToolName, JsonInput, MoveTemp(Context));
	}

	bool FToolset::IsEnabled() const
	{
		if (!bEnabled)
		{
			return false;
		}
		if (!AllowsCaseDistinctToolNames())
		{
			return true;
		}
		RefreshNameFilters(GetJsonSchemaInternal());
		return bEnabledByFilters;
	}

	void FToolset::SetEnabled(bool bInEnabled)
	{
		bEnabled = bInEnabled;
	}

	void FToolset::SetNameFilters(
		const TArray<FString>& BlockPatterns, const TArray<FString>& AllowPatterns)
	{
		// Compile patterns once for use at both toolset and tool level.
		CompiledBlockPatterns = Internal::CompilePatterns(BlockPatterns);
		CompiledAllowPatterns = Internal::CompilePatterns(AllowPatterns);
		bFiltersApplied = false;
		RefreshNameFilters(GetJsonSchemaInternal());
		SetEnabled(AllowsCaseDistinctToolNames() || bEnabledByFilters);
	}

	bool FToolset::IsToolEnabled(const FString& FullToolName) const
	{
		return IsEnabled() && !DisabledTools.Contains(AllowsCaseDistinctToolNames() ? FullToolName : FullToolName.ToLower());
	}

	TArray<FString> FToolset::ListToolNames() const
	{
		TArray<FString> ToolNames = GetJsonSchemaInternal().ListToolNames();
		const FString Prefix = GetToolsetName() + TEXT(".");
		for (FString& ToolName : ToolNames)
		{
			if (!ToolName.IsEmpty() && !ToolName.Contains(TEXT(".")))
			{
				ToolName = Prefix + ToolName;
			}
		}
		return ToolNames;
	}

	bool FToolset::HasRegisteredToolName(const FString& FullToolName) const
	{
		return ListToolNames().ContainsByPredicate([&FullToolName](const FString& Name) { return FCaseSensitiveToolNameKeyFuncs::Matches(Name, FullToolName); });
	}

	FString FToolset::ResolveRegisteredToolName(const FString& RequestedName)
	{
		if (AllowsCaseDistinctToolNames())
		{
			return RequestedName;
		}
		const FToolsetJsonSchema Schema = GetJsonSchemaInternal();
		if (Schema.IsEmpty())
		{
			return RequestedName;
		}

		// Toolsets can replace their catalog after registration.
		if (RegisteredToolNameSchema.Pin() != Schema.GetJsonObject())
		{
			RegisteredToolNameSchema = Schema.GetJsonObject();
			RegisteredToolNames.Reset();
			const FString Prefix = GetToolsetName() + TEXT(".");
			for (FString ToolName : Schema.ListToolNames())
			{
				ToolName.RemoveFromStart(Prefix, ESearchCase::IgnoreCase);
				FString& RegisteredName = RegisteredToolNames.FindOrAdd(ToolName, ToolName);
				if (!RegisteredName.Equals(ToolName, ESearchCase::CaseSensitive))
				{
					RegisteredName.Reset();
				}
			}
		}

		const FString* RegisteredName = RegisteredToolNames.Find(RequestedName);
		return RegisteredName && !RegisteredName->IsEmpty() ? *RegisteredName : RequestedName;
	}

	FToolsetJsonSchema FToolset::GetJsonSchema() const
	{
		if (!bEnabled)
		{
			return FToolsetJsonSchema();
		}
		if (AllowsCaseDistinctToolNames())
		{
			RefreshNameFilters(GetJsonSchemaInternal());
			return bEnabledByFilters ? CachedFilteredSchema : FToolsetJsonSchema();
		}
		const FToolsetJsonSchema Schema = GetJsonSchemaInternal();

		if (DisabledTools.IsEmpty())
		{
			return Schema;
		}

		const TSharedPtr<FJsonObject>& Object = Schema.GetJsonObject();
		if (bFiltersApplied && FilteredSchemaSource == Object)
		{
			return CachedFilteredSchema;
		}
		bFiltersApplied = true;
		FilteredSchemaSource = Object;
		CachedFilteredSchema = FilterSchemaTools(Schema, GetToolsetName(), [this](const FString& Name) { return IsToolEnabled(Name); });
		return CachedFilteredSchema;
	}

	void FToolset::RefreshNameFilters(const FToolsetJsonSchema& Schema) const
	{
		const bool bCaseDistinct = AllowsCaseDistinctToolNames();
		const TSharedPtr<FJsonObject>& Object = Schema.GetJsonObject();
		if (bCaseDistinct)
		{
			if (bFiltersApplied && FilteredSchemaSource == Object)
			{
				return;
			}
			bFiltersApplied = true;
			FilteredSchemaSource = Object;
			CachedFilteredSchema = Schema;
		}
		// Apply to the toolset itself.
		bEnabledByFilters = Internal::IsNameAllowed(GetToolsetName(), CompiledBlockPatterns, CompiledAllowPatterns);
		DisabledTools.Reset();
		AdvertisedToolNames.Reset();

		// Apply to individual tools.
		TArray<FString> ToolNames = Schema.ListToolNames();
		if (ToolNames.IsEmpty())
		{
			// Disable the toolset whether the toolset has no tools or a permission provider withholds them all.
			bEnabledByFilters = false;
			return;
		}
		for (FString& ToolName : ToolNames)
		{
			if (!ToolName.IsEmpty() && !ToolName.Contains(TEXT(".")))
			{
				ToolName = GetToolsetName() + TEXT(".") + ToolName;
			}
			if (bCaseDistinct)
			{
				AdvertisedToolNames.Add(ToolName);
			}
			if (!Internal::IsNameAllowed(ToolName, CompiledBlockPatterns, CompiledAllowPatterns))
			{
				DisabledTools.Add(bCaseDistinct ? ToolName : ToolName.ToLower());
			}
		}
		bEnabledByFilters &= ToolNames.ContainsByPredicate([this, bCaseDistinct](const FString& ToolName) { return !DisabledTools.Contains(bCaseDistinct ? ToolName : ToolName.ToLower()); });
		if (!bCaseDistinct || DisabledTools.IsEmpty())
		{
			return;
		}

		CachedFilteredSchema = FilterSchemaTools(Schema, GetToolsetName(), [this](const FString& Name) { return !DisabledTools.Contains(Name); });
	}

}  // namespace UE::ToolsetRegistry
