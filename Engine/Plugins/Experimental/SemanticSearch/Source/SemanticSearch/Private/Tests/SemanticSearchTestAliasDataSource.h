// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "ContentBrowserDataSource.h"
#include "ContentBrowserItemPath.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"
#include "UObject/SoftObjectPath.h"

#include "SemanticSearchTestAliasDataSource.generated.h"

/**
 * A Content Browser data source for the automation tests that only provides aliases, so a test can give an asset an
 * alias in another folder without the ContentBrowserAliasDataSource plugin. It lists no items. Create it with
 * NewObject, call Initialize and activate it on the UContentBrowserDataSubsystem; Shutdown unregisters it again.
 * Game thread only.
 */
UCLASS(Transient)
class USemanticSearchTestAliasDataSource : public UContentBrowserDataSource
{
	GENERATED_BODY()

public:
	/** Makes AliasPath, an internal path such as /Game/Folder/Alias, the only alias of SourcePath. */
	void SetAlias(const FSoftObjectPath& SourcePath, const FString& AliasPath)
	{
		Aliases.Add(SourcePath, FName(AliasPath));
		++AliasesRevision;
	}

	/** Removes every alias. */
	void ClearAliases()
	{
		Aliases.Reset();
		++AliasesRevision;
	}

	using UContentBrowserDataSource::GetAliasesForPath;
	virtual TArray<FContentBrowserItemPath> GetAliasesForPath(const FSoftObjectPath& InInternalPath) const override
	{
		TArray<FContentBrowserItemPath> Result;
		if (const FName* AliasPath = Aliases.Find(InInternalPath))
		{
			Result.Emplace(*AliasPath, EContentBrowserPathType::Internal);
		}
		return Result;
	}

	UE_EXPERIMENTAL_OVERRIDE(6.0, "Bulk alias access is new and may change.")
	virtual void EnumerateAliases(TFunctionRef<void(const FSoftObjectPath& InSourcePath, const FContentBrowserItemPath& InAlias)> InCallback) const override
	{
		for (const TPair<FSoftObjectPath, FName>& Alias : Aliases)
		{
			InCallback(Alias.Key, FContentBrowserItemPath(Alias.Value, EContentBrowserPathType::Internal));
		}
	}

	UE_EXPERIMENTAL_OVERRIDE(6.0, "Bulk alias access is new and may change.")
	virtual uint32 GetAliasesRevision() const override
	{
		return AliasesRevision;
	}

private:
	TMap<FSoftObjectPath, FName> Aliases;
	uint32 AliasesRevision = 0;
};
