// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Settings/ChaosVDCoreSettings.h"
#include "ChaosVDRecordingDetails.h"
#include "ChaosVDGeneralSettings.generated.h"

/**
 * General settings that controls how CVD behaves
 */
UCLASS(config=ChaosVD, PerObjectConfig, meta=(PythonType))
class UChaosVDGeneralSettings : public UChaosVDSettingsObjectBase
{
	GENERATED_BODY()

public:

	/** Returns the configured transport mode for the provided target type
	 * @param TargetType Build target type to evaluate
	 */
	CHAOSVD_API UE::TraceBasedDebuggers::ETraceTransportMode GetTransportModeForTargetType(EBuildTargetType TargetType) const;

	/** Sets a specific transport mode for the provided target type
	 * @param TargetType Build target type to evaluate
	 * @param NewTransportMode New transport mode to use for the provided target
	 */
	CHAOSVD_API void SetTransportModeForTargetType(EBuildTargetType TargetType, UE::TraceBasedDebuggers::ETraceTransportMode NewTransportMode);

PRAGMA_DISABLE_DEPRECATION_WARNINGS
	UE_DEPRECATED(5.8, "Use GetTransportModeForTargetType")
	CHAOSVD_API EChaosVDTransportMode GetTransportModeForTarget(EBuildTargetType TargetType) const;

	UE_DEPRECATED(5.8, "Use SetTransportModeForTargetType")
	CHAOSVD_API void SetTransportModeForTarget(EBuildTargetType TargetType, EChaosVDTransportMode NewTransportMode);
PRAGMA_ENABLE_DEPRECATION_WARNINGS

	/** If true, CVD will only load frames that have solver data in them - Only takes effect before loading a file */
	UPROPERTY(Config, EditAnywhere, Category = "Session Data Loading")
	bool bTrimEmptyFrames = true;

	/** How many Game thread frames CVD should queue internally before making them available in the visualization and timeline controls - Only takes effect before loading a file */
	UPROPERTY(Config, EditAnywhere, Category = "Session Data Loading")
	int32 MaxGameThreadFramesToQueueNum = 10;

	/** If true, CVD will only load collision geometry that is visible */
	UPROPERTY(Config, EditAnywhere, Category = "Performance | Streaming")
	bool bStreamingSystemEnabled = true;

	/** Extent size of the box used for calculate what should be streamed in */
	UPROPERTY(Config, EditAnywhere, Category = "Performance | Streaming")
	float StreamingBoxExtentSize = 10000.0f;

	/** If set to true CVD will process any updates to the streaming accel structure in worker threads, in between streaming updates */
	UPROPERTY(Config, EditAnywhere, Category = "Performance | Streaming")
	bool bProcessPendingOperationsQueueInWorkerThread = true;

	/** If set to true CVD will keep the scene outliner up to date as the recording is played. If during the recording a
	 * significant amount of objects are loaded/unloaded, the performance impact will be significant enough to degrade the playback stability. */
	UPROPERTY(Config, EditAnywhere, Category = "Performance | Scene Outliner")
	bool bUpdateSceneOutlinerDuringPlayback = true;

	/** How many times CVD will attempt to connect to a live trace or load from file session if the first attempt failed */
	UPROPERTY(Config, EditAnywhere, Category = Connection)
	int32 MaxConnectionRetries = 14;

	/** If True, any traces done to memory will also be saved to disk at the same time in the user's document folder (or a user specified folder). This is not saved by design */
	UPROPERTY(EditAnywhere, Category = Connection)
	bool bSaveRecordingsToDisk = true;

	/** Custom path where recordings will be saved from. By default, recordings are saved in a Chaos Visual Debugger folder in the documents folder */
	UPROPERTY(Config, EditAnywhere, Category = Connection)
	FFilePath DefaultSavePathOverride;

	/** If True, playback will start automatically after a recording started, and we successfully connect to it */
	UPROPERTY(Config, EditAnywhere, Category = Connection)
	bool bAutoStartLiveSessionsPlayback = true;

	/**
	 * If true, CVD will skip data whose binary format is not guaranteed to be backwards compatible
	 * (e.g. raw-serialized structs).
	 * This prevents crashes when opening a recording made with a different executable than the viewer.
	 *
	 * When enabled, any skipped data types are reported in a dialog after loading.
	 * Disable this only when you are certain the recording was made with the same binary as the viewer.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Backwards Compatibility")
	bool bSafeLoadingMode = true;

	/**
	 * If true, particle extra data (the structs traced with CVD_TRACE_PARTICLE_EXTRA_DATA) is loaded and shown in the
	 * particle details panel. Entries whose struct changed since the recording are skipped.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Backwards Compatibility")
	bool bLoadParticleExtraData = true;

	/** If true, a warning dialog is shown after loading when non-backwards-compatible data was processed
	 *  with Safe Loading Mode disabled. Uncheck to suppress the warning. */
	UPROPERTY(Config, EditAnywhere, Category = "Backwards Compatibility")
	bool bShowUnsafeDataWarning = true;

	/** If true, an informational dialog is shown after loading when data types were skipped because
	 *  Safe Loading Mode is enabled. Uncheck to suppress the warning. */
	UPROPERTY(Config, EditAnywhere, Category = "Backwards Compatibility")
	bool bShowSafeModeSkippedWarning = true;

private:
	/** [DEBUG Setting] Default Data Transport for Game Servers - Used to change the transport mode for the trace data. This is not saved by design */
	UPROPERTY(EditAnywhere, Category = Connection)
	UE::TraceBasedDebuggers::ETraceTransportMode GameServerDataTransportMode = UE::TraceBasedDebuggers::ETraceTransportMode::Direct;

	/** [DEBUG Setting] Default Data Transport for Game Clients - Used to change the transport mode for the trace data. This is not saved by design */
	UPROPERTY(EditAnywhere, Category = Connection)
	UE::TraceBasedDebuggers::ETraceTransportMode GameClientDataTransportMode = UE::TraceBasedDebuggers::ETraceTransportMode::Direct;
};
