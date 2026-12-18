// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/ICookInfo.h"

#if WITH_EDITOR

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "UObject/CookEnums.h"
#include "UObject/NameTypes.h"

namespace UE::Cook
{

/**
 * An ICookInfo for callers of cook APIs, such as UAssetManager::ModifyCook, that run outside of the cookcommandlet.
 * It reports a singleprocess, non-DLC, non-incremental cook that has no output folders and has not requested any
 * packages. Callers set the public fields to report the platforms and settings they need.
 * RegisterCollector and RegisterArtifact skip registration, and release the in argument immediately, deleting it if
 * the caller does not hold its own reference to it.
 */
class FCookInfoStub : public ICookInfo
{
public:
	virtual ~FCookInfoStub() = default;

	COREUOBJECT_API virtual FInstigator GetInstigator(FName PackageName) const override;
	COREUOBJECT_API virtual TArray<FInstigator> GetInstigatorChain(FName PackageName) const override;
	COREUOBJECT_API virtual ECookType GetCookType() const override;
	COREUOBJECT_API virtual ERequiredReachability GetRequiredReachability() const override;
	COREUOBJECT_API virtual ECookingDLC GetCookingDLC() const override;
	COREUOBJECT_API virtual FString GetDLCName() const override;
	COREUOBJECT_API virtual FString GetBasedOnReleaseVersion() const override;
	COREUOBJECT_API virtual FString GetCreateReleaseVersion() const override;
	COREUOBJECT_API virtual EProcessType GetProcessType() const override;
	COREUOBJECT_API virtual ECookValidationOptions GetCookValidationOptions() const override;
	COREUOBJECT_API virtual bool IsIncremental() const override;
	COREUOBJECT_API virtual TArray<const ITargetPlatform*> GetSessionPlatforms() const override;
	COREUOBJECT_API virtual FString GetCookOutputFolder(const ITargetPlatform* TargetPlatform) const override;
	COREUOBJECT_API virtual FString GetCookMetadataOutputFolder(const ITargetPlatform* TargetPlatform) const override;
	COREUOBJECT_API virtual const TSet<IPlugin*>* GetEnabledPlugins(const ITargetPlatform* TargetPlatform) const override;
	COREUOBJECT_API virtual ICookedPackageWriter::FCookCapabilities GetCookCapabilities(
		const ITargetPlatform* TargetPlatform) const override;
	COREUOBJECT_API virtual TOptional<bool> IsCookedInBaseGame(FName PackageName, const ITargetPlatform* TargetPlatform) const override;
	COREUOBJECT_API virtual void RegisterCollector(IMPCollector* Collector,
		EProcessType ProcessType = EProcessType::AllMPCook) override;
	COREUOBJECT_API virtual void UnregisterCollector(IMPCollector* Collector) override;
	COREUOBJECT_API virtual void RegisterArtifact(ICookArtifact* Artifact) override;
	COREUOBJECT_API virtual void UnregisterArtifact(ICookArtifact* Artifact) override;
	COREUOBJECT_API virtual void GetCulturesToCook(TArray<FString>& OutCulturesToCook) const override;

public:
	/** Returned from GetSessionPlatforms. */
	TArray<const ITargetPlatform*> SessionPlatforms;
	/** Returned from GetCookType. ICookInfo promises this is never ECookType::Unknown. */
	ECookType CookType = ECookType::ByTheBook;
	/** Returned from GetRequiredReachability. */
	ERequiredReachability RequiredReachability = ERequiredReachability::UsedInGame;
};

} // namespace UE::Cook

#endif // WITH_EDITOR
