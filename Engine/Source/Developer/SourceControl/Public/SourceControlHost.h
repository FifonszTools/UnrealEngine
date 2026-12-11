// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ContainersFwd.h"

#define UE_API SOURCECONTROL_API

class FLinkerInstancingContext;
class UObject;
class UPackage;
struct FAnalyticsEventAttribute;

/** What source control needs from the engine and editor above it. The editor registers the implementation. */
class ISourceControlHost
{
public:
	UE_API static ISourceControlHost& Get();

	/** Null restores the default host, which knows of no worlds and has no analytics. */
	UE_API static void Set(ISourceControlHost* Host);

	virtual bool IsWorldPackage(UPackage* Package) const = 0;

	/** The package of the world the object is part of, if any. */
	virtual UPackage* GetWorldPackage(const UObject* Object) const = 0;

	/** Adds the world packages of the loaded levels that keep external actors or objects in any of the paths. */
	virtual void GetWorldPackagesUsingExternalPaths(const TSet<FString>& ExternalPaths, TSet<UPackage*>& OutPackages) const = 0;

	/** Adds the world packages of the loaded levels that would load any of the packages as dynamic imports, e.g. entities saved as external files. */
	virtual void GetWorldPackagesUsingDynamicImports(const TArray<FString>& PackageNames, TSet<UPackage*>& OutPackages) const = 0;

	/** Called with the context a package is about to be loaded for diffing with. */
	virtual void PrepareLoadForDiff(FLinkerInstancingContext& Context) const = 0;

	/** Returns false when there is no analytics to record to. */
	virtual bool RecordAnalyticsEvent(const FString& EventName, const TArray<FAnalyticsEventAttribute>& Attributes) const = 0;

	virtual void RaiseScriptError(const FString& Message) const = 0;

protected:
	virtual ~ISourceControlHost() = default;
};

#undef UE_API
