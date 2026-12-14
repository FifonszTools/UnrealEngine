// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AsyncFunctionResult/AsyncFunctionResult.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Templates/Function.h"
#include "UObject/ObjectMacros.h"

#include <atomic>

#include "ArtifactInstallerScriptingTypes.generated.h"

/** Summary of one UArtifactManifest asset discovered in the editor. */
USTRUCT(meta = (PythonType))
struct FArtifactManifestInfo
{
	GENERATED_BODY()

	/** Full object path of the UArtifactManifest asset (for example /MetaHumanBodyTracker/DA_ArtifactManifest.DA_ArtifactManifest). */
	UPROPERTY(meta = (PythonReadOnly))
	FString ManifestPath;

	/** Owning plugin name derived from the manifest's mount point, or empty for project content. */
	UPROPERTY(meta = (PythonReadOnly))
	FString PluginName;

	/** True when every file pinned by the manifest is already present locally with a matching version record and discoverable in the Asset Registry. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bInstalled = false;
};

/** Result of ListArtifactManifests, including the unfiltered match count and truncation state. */
USTRUCT(meta = (PythonType))
struct FArtifactManifestListResult
{
	GENERATED_BODY()

	/** Discovered manifests up to MaxResults, sorted by ManifestPath. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FArtifactManifestInfo> Manifests;

	/** Total number of matching manifests before applying MaxResults. */
	UPROPERTY(meta = (PythonReadOnly))
	int32 TotalCount = 0;

	/** True when TotalCount exceeds the number of entries returned in Manifests. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bTruncated = false;
};

/** Result returned by InstallArtifactsAsync once all manifest artifacts are ready to use. */
USTRUCT(meta = (PythonType))
struct FArtifactInstallResult
{
	GENERATED_BODY()

	/** True when every required file was already installed locally and no download was needed. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bAlreadyInstalled = false;

	/** Combined size in bytes of the files downloaded during this call (0 when everything was already installed). */
	UPROPERTY(meta = (PythonReadOnly))
	int64 TotalBytes = 0;

	/** Mounted destination paths of the files downloaded during this call (empty when everything was already installed). */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FString> InstalledFiles;
};

/** Pending result of InstallArtifactsAsync. Read Error first; when empty, Value holds FArtifactInstallResult. */
UCLASS()
class UArtifactInstallAsyncResult : public UAsyncFunctionResult
{
	GENERATED_BODY()

public:
	/** Installation payload; meaningful only after successful completion with an empty Error. */
	UPROPERTY(meta = (PythonReadOnly))
	FArtifactInstallResult Value;

	/** Requests cancellation of the running installation. Settled with an error starting with [Canceled]. */
	UFUNCTION(meta = (PythonCallable), Category = "Artifact Installer")
	void Cancel();

	/** Fraction of the operation completed in [0, 1], or -1 while progress is not yet known. */
	UFUNCTION(meta = (PythonCallable), Category = "Artifact Installer")
	float GetProgress() const;

	bool SetValue(FArtifactInstallResult&& InValue);
	void SetCancelHandler(TFunction<void()> InCancelHandler);
	void ClearCancelHandler();
	void SetProgress(float InFraction);

private:
	TFunction<void()> CancelHandler;
	std::atomic<float> Progress{-1.0f};
};
