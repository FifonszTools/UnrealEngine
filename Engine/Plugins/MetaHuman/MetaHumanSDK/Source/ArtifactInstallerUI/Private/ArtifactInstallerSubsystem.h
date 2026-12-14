// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ArtifactInstallFlow.h"
#include "ArtifactInstallerScriptingTypes.h"
#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Delegates/IDelegateInstance.h"
#include "EditorSubsystem.h"
#include "Templates/UniquePtr.h"
#include "ToolsetCore/ToolsetProvider.h"
#include "UObject/ObjectPtr.h"

#include "ArtifactInstallerSubsystem.generated.h"

class FArtifactInstallRequest;
struct FArtifactInstallStatus;
namespace UE::Toolset { class FToolsetRegistration; }

// Registered with ToolsetCore in Initialize/Deinitialize and gated by the ArtifactInstaller.EnableToolset CVar.
// Python can still call every PythonCallable method directly when the MCP toolset CVar is disabled.
/**
 * Discovers and interactively installs on-demand artifact manifests (UArtifactManifest assets) such as optional model
 * files required by editor plugins.
 *
 * Workflow:
 * 1. Call ListArtifactManifests (optionally filtered by PluginName) if you do not already have a ManifestPath from an
 *    error message.
 * 2. Before calling InstallArtifactsAsync(ManifestPath), let the user know that Unreal Editor may open a consent dialog
 *    so they can review the download size, disk space, and any required license agreements directly in the editor before
 *    downloading begins. Then call InstallArtifactsAsync(ManifestPath).
 *
 * Only one artifact installation can run at a time across the editor process. Operations do not create or modify
 * undoable editor transactions. ListArtifactManifests raises on invalid arguments with "[InvalidArgument:Param] reason";
 * InstallArtifactsAsync reports failures via Result.Error with a bracketed label ([InvalidArgument:ManifestPath],
 * [AlreadyInProgress], [InstallFailed], [Canceled], or [TimedOut]).
 */
UCLASS()
class UArtifactInstallerSubsystem : public UEditorSubsystem, public IToolsetProvider
{
	GENERATED_BODY()

public:
	UArtifactInstallerSubsystem();
	virtual ~UArtifactInstallerSubsystem() override;

	//~ Begin UEditorSubsystem Interface
	virtual void Initialize(FSubsystemCollectionBase& InCollection) override;
	virtual void Deinitialize() override;
	//~ End UEditorSubsystem Interface

	//~ Begin IToolsetProvider Interface
	virtual bool UsesInstanceDispatch() const override { return true; }
	virtual UObject* ResolveToolDispatchTarget() const override;
	//~ End IToolsetProvider Interface

	/**
	 * Lists UArtifactManifest assets discovered by the Asset Registry along with their owning plugin name and local
	 * installation status. Does not contact any online service. Waits for the Asset Registry scan to finish if it is
	 * still gathering.
	 * Raises [InvalidArgument:MaxResults] when MaxResults is negative.
	 *
	 * @param PluginName Optional plugin name filter (case-insensitive, exact match against the manifest's owning plugin). Empty lists manifests from all plugins and project content.
	 * @param MaxResults Maximum number of manifest entries to return (default 50). Pass 0 to return only TotalCount and bTruncated without entries.
	 * @return Matching manifests sorted by ManifestPath, plus TotalCount before capping and bTruncated.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Read"), Category = "Artifact Installer")
	FArtifactManifestListResult ListArtifactManifests(const FString& PluginName = TEXT(""), int32 MaxResults = 50) const;

	/**
	 * Installs all missing files pinned by a manifest using Unreal Editor's interactive consent dialog and progress
	 * toast. If every file is already installed locally, completes immediately with bAlreadyInstalled set to true and
	 * shows no UI. Otherwise, Unreal Editor displays a consent window so the user can review download size, available
	 * disk space, and any required license agreements before downloading starts.
	 *
	 * IMPORTANT FOR AI AGENTS: License agreements and download size confirmation are presented to the user in the
	 * Unreal Editor UI and cannot be accepted programmatically. Before invoking this tool, tell the user to check the
	 * Unreal Editor window to review and accept the prompt so installation can proceed.
	 *
	 * Failures settle Result.Error with one of:
	 *   [InvalidArgument:ManifestPath] ManifestPath is empty or malformed.
	 *   [AlreadyInProgress] Another artifact installation is active in the editor.
	 *   [InstallFailed] Manifest missing/invalid, offline, service error, insufficient disk space, consent window unavailable, or download/verification failed.
	 *   [Canceled] Canceled by the user (in the consent dialog or progress toast) or caller before completion; already-installed files are kept.
	 *   [TimedOut] Exceeded the operation timeout.
	 *
	 * @param ManifestPath REQUIRED. Full object path to a UArtifactManifest asset (for example /MetaHumanBodyTracker/DA_ArtifactManifest.DA_ArtifactManifest).
	 * @return Pending async result whose Value holds FArtifactInstallResult.
	 */
	UFUNCTION(meta = (PythonCallable, AICallable, AIAccessMode = "Write"), Category = "Artifact Installer")
	UArtifactInstallAsyncResult* InstallArtifactsAsync(const FString& ManifestPath);

	void SetToolsetEnabled(bool bInEnabled);

private:
#if WITH_DEV_AUTOMATION_TESTS
	friend class FArtifactInstallerScriptingSpec;
#endif
	void ClearActiveOperation();
	bool TickActiveOperation(float InDeltaTime);
	void CancelActiveOperation(const FString& InError);
	void OnInstallerRequestStarted(const TSharedRef<FArtifactInstallRequest>& InRequest);
	void OnInstallerStatusChanged(const TSharedRef<FArtifactInstallRequest>& InRequest, const FArtifactInstallStatus& InStatus);

	TUniquePtr<UE::Toolset::FToolsetRegistration> ToolsetRegistration;
	FArtifactInstallFlow::FCancel ActiveFlowCancel;
	FTSTicker::FDelegateHandle ActiveTickerHandle;
	FDelegateHandle RequestStartedHandle;
	FDelegateHandle StatusChangedHandle;
	TWeakPtr<FArtifactInstallRequest> ObservedRequest;
	int64 ObservedTotalBytes = 0;
	TArray<FString> ObservedFiles;
	bool bObservedDownload = false;
	bool bStartingFlow = false;
	double ActiveDeadlineSeconds = 0.0;
	bool bDeinitializing = false;

	UPROPERTY(Transient)
	TObjectPtr<UArtifactInstallAsyncResult> PendingResult;
};
