// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "ToolsetRegistry/ToolsetDefinition.h"
#include "ToolsetRegistry/ToolsetImage.h"

#include "FuelHostToolset.generated.h"

class USceneCaptureComponent2D;
class UWorld;

USTRUCT(BlueprintType)
struct FUCMountPluginResult
{
	GENERATED_BODY()

	/** Set to the return value of TryMountPluginByName */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	bool bMounted = false;

	/** Plugin name, echoed back. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString PluginName;

	/**
	 * Names of the plugins that were mounted — bare plugin names as returned by TryMountPluginByName
	 * (e.g. "Niagara"), NOT "/MountName/" mount paths. Empty when bMounted is false. The field name is
	 * retained for MCP-result schema stability.
	 */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	TArray<FString> MountedPaths;

	/** Error message when mounting failed; empty on success. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString Error;
};

USTRUCT(BlueprintType)
struct FUCCollectGarbageResult
{
	GENERATED_BODY()

	/** True when the collector is enabled in this session and the collection ran. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	bool bCollected = false;

	/** Live UObject count immediately before the collection. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	int32 NumObjectsBefore = 0;

	/** Live UObject count after the collection and full purge. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	int32 NumObjectsAfter = 0;

	/** Wall time of the reachability analysis plus purge, in milliseconds. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	float DurationMs = 0.0f;
};

USTRUCT(BlueprintType)
struct FUCProcessInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	int32 Pid = 0;

	/** Resolved filesystem path of the running Fuel executable. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString ExecutablePath;

	/** Engine version string (e.g. "5.7.0-0+UE5"). */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString EngineVersion;

	/** ISO8601 timestamp the process reported here (right now). */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString NowUtc;
};

USTRUCT(BlueprintType)
struct FUCRunCommandletResult
{
	GENERATED_BODY()

	/** True when the commandlet returned exit code 0. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	bool bOk = false;

	/** Commandlet exit code (0 = success). */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	int32 ExitCode = 0;

	/** Wall-clock duration of the run, in milliseconds. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	double DurationMs = 0.0;

	/** Captured Warning/Error/Fatal log lines from the run (capped at 100). */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	TArray<FString> Diagnostics;

	/** Non-empty when the request was malformed (e.g. empty input); the commandlet did not run. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString Error;
};

USTRUCT(BlueprintType)
struct FUCShutdownResult
{
	GENERATED_BODY()

	/** Always true — the exit request was accepted; the process tears down right after this reply is sent. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	bool bOk = true;

	/** Human-readable confirmation. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString Message;
};

USTRUCT(BlueprintType)
struct FFuelEnsureRenderingResult
{
	GENERATED_BODY()

	/** True once rendering is available in this process, including when an earlier call brought it up. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	bool bRenderingAvailable = false;

	/** Wall time of this call, in milliseconds: the bring-up on the first successful call, next to nothing after. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	float DurationMs = 0.0f;

	/** Why the bring-up failed; empty on success. A failure after RHIInit is final for the process. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString Error;
};

USTRUCT(BlueprintType)
struct FFuelCaptureLevelResult
{
	GENERATED_BODY()

	/** The rendered image, PNG-encoded, with the camera it was taken from. Unset on failure. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	TOptional<FToolsetImage> Image;

	/** Image width in pixels. Zero on failure. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	int32 Width = 0;

	/** Image height in pixels. Zero on failure. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	int32 Height = 0;

	/** Where the camera was, given or framed. Pass it back as CameraTransform to capture the same view again. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FTransform CameraTransform;

	/** Frames rendered, including those spent waiting for shaders and asset builds. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	int32 NumFramesRendered = 0;

	/** Wall time of this call in milliseconds, including bringing rendering up on the first capture. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	float DurationMs = 0.0f;

	/** Why the capture failed; empty on success. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString Error;
};

USTRUCT(meta = (PythonType))
struct FFuelCreatePlayWorldResult
{
	GENERATED_BODY()

	/** The newly created headless PIE play world; null on failure. */
	UPROPERTY(meta = (PythonReadOnly))
	TObjectPtr<UWorld> PlayWorld = nullptr;

	/** Why creation failed; empty on success. */
	UPROPERTY(meta = (PythonReadOnly))
	FString Error;
};

USTRUCT(BlueprintType)
struct FUCExecConsoleCommandResult
{
	GENERATED_BODY()

	/** True when the request was well-formed and dispatched; see bHandled for whether a command actually matched. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	bool bOk = false;

	/** True when the console manager or a self-registered exec recognized and ran the command. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	bool bHandled = false;

	/** Command echoed back, trimmed. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString Command;

	/** Everything the command printed while it ran (CVar value reports, command output, etc.). */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString Output;

	/** Non-empty when the request was malformed (e.g. empty input); nothing was executed. */
	UPROPERTY(BlueprintReadOnly, Category = "FuelHostToolset")
	FString Error;
};

/**
 * Host-side controls and metadata for the Fuel process itself.
 * Wraps the -daemon built-ins (mount-plugin, listcommandlets) and its commandlet
 * dispatch (RunCommandlet, RunPython) so they're reachable through MCP as typed
 * tools alongside any future Fuel-specific helpers.
 */
UCLASS(MinimalAPI)
class UFuelHostToolset : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/**
	 * Register the content mount point for a plugin that wasn't auto-mounted at
	 * startup. Useful when an asset-inspect / asset-modify operation hits a
	 * "/<PluginName>/..." path that isn't yet visible to the Asset Registry.
	 */
	UFUNCTION(meta = (AICallable))
	static FUCMountPluginResult MountPlugin(const FString& PluginName);

	/**
	 * Run a full garbage collection (reachability analysis + purge) and return the live-object
	 * counts around it. Only long-lived sessions (-daemon / -interactive / -mcp) have a working
	 * collector (see EnableGarbageCollectionForLongLivedSession); in a single-shot run the result
	 * reports bCollected=false and nothing happens — by design, that process is about to exit
	 * anyway. Do NOT use SystemLibrary.CollectGarbage from scripts here: it dereferences
	 * the null GEngine (crash), and even under an engine it only pokes a tick-driven timer no
	 * tick in this host would observe. BlueprintCallable deliberately: it is what exposes the
	 * function to the python glue (unreal.FuelHostToolset.collect_garbage()); tools
	 * without it stay MCP-only.
	 */
	UFUNCTION(BlueprintCallable, Category = "FuelHostToolset", meta = (AICallable))
	static FUCCollectGarbageResult CollectGarbage();

	/**
	 * One-time garbage-collector bring-up for long-lived sessions; game thread, called by
	 * FFuel::Run before dispatching -daemon / -interactive / -mcp (no-op if already
	 * done). The curated boot deliberately never closes the disregard-for-GC pool —
	 * GIsInitialLoad stays true and CollectGarbage silently skips — so a single-shot run pays
	 * nothing. This closes the pool (assembling token streams and rooting the boot set) while
	 * leaving CDOs lazy, which the matching CoreUObject change makes safe in both the modular and
	 * monolithic hosts. Not a UFUNCTION: host plumbing, not a tool.
	 */
	static void EnableGarbageCollectionForLongLivedSession();

	/**
	 * Return the names of every UCommandlet subclass that's loaded and
	 * non-abstract. Output matches the daemon's `listcommandlets` built-in:
	 * names are stripped of the trailing "Commandlet" suffix.
	 */
	UFUNCTION(meta = (AICallable))
	static TArray<FString> ListCommandlets();

	/** Return basic process info (PID, exe path, engine version, current UTC time). */
	UFUNCTION(meta = (AICallable))
	static FUCProcessInfo GetProcessInfo();

	/**
	 * Run a commandlet by command line — the MCP equivalent of the -daemon's
	 * commandlet dispatch. Accepts either a bare "Foo [args]" (normalized to
	 * "-run=Foo [args]") or a full "-run=Foo [args]" line. Runs synchronously on
	 * the game thread, so a long commandlet blocks other MCP calls until it
	 * finishes (the async/threaded path is a deferred follow-up).
	 */
	UFUNCTION(meta = (AICallable))
	static FUCRunCommandletResult RunCommandlet(const FString& CommandLine);

	/**
	 * Run a Python script file through the PythonScript commandlet
	 * (-run=PythonScript -Script=<ScriptPath>). Backslashes in the path are
	 * normalized to forward slashes to dodge FParse's quoted-string escaping.
	 * Runs synchronously on the game thread.
	 */
	UFUNCTION(meta = (AICallable))
	static FUCRunCommandletResult RunPython(const FString& ScriptPath);

	/**
	 * Gracefully shut the Fuel process down — the MCP equivalent of the
	 * -daemon's `quit`. Requests engine exit; the -mcp idle loop notices on its next
	 * tick and tears the process down, which auto-removes the sentinel marker. The
	 * reply is sent before the process exits.
	 */
	UFUNCTION(meta = (AICallable))
	static FUCShutdownResult Shutdown();

	/**
	 * Execute a console command (CVar set/query, or any registered console command) and return
	 * whatever it printed. Routed through the console manager and self-registered execs — the same
	 * path that backs console input in a headless process — not through GEngine, which has no live
	 * instance during the -mcp idle loop. Runs synchronously on the game thread.
	 */
	UFUNCTION(meta = (AICallable))
	static FUCExecConsoleCommandResult ExecConsoleCommand(const FString& Command);

	/**
	 * Bring rendering up in this process, if it isn't already: a real RHI, shaders and the render setup the
	 * process boots without, so a session that never renders pays nothing. Content loaded before the call gets
	 * its render resources here. Worlds that already exist still need PrepareWorldForRendering. Game thread.
	 */
	UFUNCTION(BlueprintCallable, Category = "FuelHostToolset", meta = (AICallable))
	static FFuelEnsureRenderingResult EnsureRendering();

	/**
	 * Give World a renderer scene, bringing rendering up first if it isn't already. A world created before
	 * rendering came up has a no-op scene, so nothing in it renders until this is called. Returns the error,
	 * empty on success. Python only: a world can't be passed through MCP.
	 */
	UFUNCTION(BlueprintCallable, Category = "FuelHostToolset")
	static FString PrepareWorldForRendering(UWorld* World);

	/**
	 * Render Capture's view into its texture target. This host doesn't tick, so each frame is bracketed the way
	 * FEngineLoop::Tick would; materials compile on first draw, so it renders until no shader work is queued, then
	 * NumFrames more for temporal effects (auto exposure, Lumen) to settle. Brings rendering up and prepares the
	 * capture's world first. Returns the error, empty on success. Python only.
	 */
	UFUNCTION(BlueprintCallable, Category = "FuelHostToolset")
	static FString RenderSceneCapture(USceneCaptureComponent2D* Capture, int32 NumFrames = 3);

	/**
	 * Render the editor level to a PNG and return it, to see what the level looks like. This process has no editor
	 * viewport, so use this instead of CaptureEditorViewport, CaptureGameViewport and screenshots. Brings rendering up
	 * first if it isn't already, which takes a while on the first call. Renders as a game camera would, without editor
	 * icons, until shaders and asset builds have finished, plus about a second of frames for exposure to settle.
	 * Nothing in the level ticks: Niagara systems, sequences and Blueprint logic are not advanced, so they show their
	 * state at rest. Materials that animate with time do advance.
	 *
	 * @param CameraTransform  Camera position and rotation. Unset frames FrameActors from above and in front.
	 * @param FrameActors      Labels or names of actors to frame when CameraTransform is unset. Unset or empty frames
	 *                         everything visible in the level, which can make small things hard to see.
	 * @param FieldOfView      Horizontal field of view in degrees, between 5 and 170.
	 * @param Width            Image width in pixels, between 16 and 3840.
	 * @param Height           Image height in pixels, between 16 and 2160.
	 */
	UFUNCTION(meta = (AICallable))
	static FFuelCaptureLevelResult CaptureLevel(
		TOptional<FTransform> CameraTransform,
		TOptional<TArray<FString>> FrameActors,
		float FieldOfView = 60.0f,
		int32 Width = 1280,
		int32 Height = 720);

	/**
	 * Duplicate the current editor world into a headless PIE play world, initialize its actors, and
	 * run BeginPlay without touching Slate or GUnrealEd. Advance it with TickWorld and tear it down
	 * with DestroyPlayWorld. Python only.
	 */
	UFUNCTION(meta = (PythonCallable))
	static FFuelCreatePlayWorldResult CreatePlayWorld();

	/**
	 * Advance a Fuel-created play world by NumFrames deterministic steps of DeltaSeconds seconds each,
	 * bracketing each frame and rendering any queued or capture-every-frame scene captures in World.
	 * Returns the error, empty on success. Python only.
	 */
	UFUNCTION(meta = (PythonCallable))
	static FString TickWorld(UWorld* World, float DeltaSeconds = 0.033333335f, int32 NumFrames = 1);

	/**
	 * Tear down a Fuel-created play world cleanly without touching Slate or GUnrealEd, restoring GWorld
	 * to the editor world. Returns the error, empty on success. Python only.
	 */
	UFUNCTION(meta = (PythonCallable))
	static FString DestroyPlayWorld(UWorld* World);

	//~ Begin UToolsetDefinition Interface
	virtual bool IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const override;
	//~ End UToolsetDefinition Interface
};
