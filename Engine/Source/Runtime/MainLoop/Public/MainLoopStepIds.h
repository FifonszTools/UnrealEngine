// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MainLoopStep.h"

// The ids of the steps that need nothing above RenderCore. They are the same for every target.
//
// What runs in which order is in the step tables, in MainLoopSteps.inl and the other MainLoop*Steps.inl. The editor and game add the core
// table and their own (Runtime/Launch/Private/LaunchEditorSteps.inl, LaunchExitSteps.inl) in AddLaunchSteps of
// Runtime/Launch/Private/LaunchLoop.cpp.
namespace UE::MainLoop::Steps
{
	// Process steps
	inline constexpr FStepId GameThread("GameThread");
	// The log keeps its lines until the Logging step has added the devices, which are sent the lines logged before
	// them. Only Logging requires it, so a loop without a log file never keeps lines.
	inline constexpr FStepId LogBacklog("LogBacklog");
	// The command line of the process, with the UE-CmdLineArgs environment variable appended.
	inline constexpr FStepId CommandLine("CommandLine");
	// Command line aliases of the project and -CmdLineFile=.
	inline constexpr FStepId CommandLineAliases("CommandLineAliases");
	// -statnamedevents and -verbosenamedevents.
	inline constexpr FStepId NamedEvents("NamedEvents");
	// Ctrl-C requests exit instead of killing the process.
	inline constexpr FStepId TerminationHandler("TerminationHandler");
	inline constexpr FStepId Platform("Platform");
	// FPlatformMisc::PlatformPreInit and the culture of the text localization. Runs after the task graph and stats.
	inline constexpr FStepId PlatformPreInit("PlatformPreInit");
	// -trace= and friends.
	inline constexpr FStepId Trace("Trace");
	// LLM, MemPro and the tagged storage of the platform.
	inline constexpr FStepId MemoryTracking("MemoryTracking");
	// The log file. Lines logged before it are kept and written when it opens. Requires PlatformPreInit and StdOut.
	inline constexpr FStepId Logging("Logging");
	// Echoes the log to stdout when -stdout is passed.
	inline constexpr FStepId StdOut("StdOut");
	// Module search paths. Ends with the FileSystemReady delayed registrations.
	inline constexpr FStepId FileSystem("FileSystem");
	inline constexpr FStepId AutoRTFM("AutoRTFM");
	// Group: all of the above.
	inline constexpr FStepId Process("Process");
	// Exit only
	inline constexpr FStepId PreExit("PreExit");
	// Broadcasts FCoreDelegates::OnEnginePreExit at exit, for a program without a UEngine. Not part of Process: required by name.
	inline constexpr FStepId EnginePreExit("EnginePreExit");

	// Core steps
	// GConfig with the ini hierarchy and command line overrides loaded, and the boot settings that come from it applied.
	inline constexpr FStepId Config("Config");
	inline constexpr FStepId TaskGraph("TaskGraph");
	// Ends with the TaskGraphSystemReady delayed registrations.
	inline constexpr FStepId ThreadPools("ThreadPools");
	// Ends with the StatSystemReady delayed registrations.
	inline constexpr FStepId Stats("Stats");
	// The EarliestPossiblePluginsLoaded delayed registrations. Runs after Plugins.EarliestPossible when a loop has it.
	inline constexpr FStepId EarlyPluginRegistrations("EarlyPluginRegistrations");
	// Broadcasts FCoreDelegates::OnInit. A step that binds to it runs before this one, one that needs its listeners done after.
	inline constexpr FStepId OnInit("OnInit");
	// FApp time and the delta of each update. Not part of Program: the core ticker only ticks in a loop that requires it.
	inline constexpr FStepId Time("Time");
	// -FixedFPS, -Seconds and the frame limit of a benchmark. Requests exit when one is reached. Not part of Program.
	inline constexpr FStepId FrameLimit("FrameLimit");
	inline constexpr FStepId IoThreadPool("IoThreadPool");
	// Creates the I/O dispatcher, before the file system. Not part of Program: AddProgramSteps requires it where Launch has one.
	inline constexpr FStepId IoDispatcherInit("IoDispatcherInit");
	// Starts the I/O dispatcher once config is read.
	inline constexpr FStepId IoDispatcherSettings("IoDispatcherSettings");
	// Console variables set in the ini files.
	inline constexpr FStepId ConsoleVariables("ConsoleVariables");
	// Session id, owner and instance name of FApp.
	inline constexpr FStepId Session("Session");
	// The names of GColorList.
	inline constexpr FStepId ColorList("ColorList");
	// Engine localization resources for the current culture.
	inline constexpr FStepId TextLocalization("TextLocalization");
	// -Benchmark, -Deterministic, -UseFixedTimeStep, -FixedSeed and the random seeds.
	inline constexpr FStepId Determinism("Determinism");
	// Oodle and the named compression formats.
	inline constexpr FStepId Compression("Compression");
	// FPlatformMisc::PlatformInit and FPlatformMemory::Init, which read console variables.
	inline constexpr FStepId PlatformInit("PlatformInit");
	// Stack walking options, remote debugging prompts and how warnings and errors are treated.
	inline constexpr FStepId ErrorHandling("ErrorHandling");
	// The timestamp form of log lines, from [LogFiles] LogTimes and -LogTimes and friends.
	inline constexpr FStepId LogTimes("LogTimes");
	// Logs the build and the machine, and deletes old log files.
	inline constexpr FStepId StartupLog("StartupLog");
	// Moves log output to its own thread unless -NoLogThread is passed.
	inline constexpr FStepId LogThread("LogThread");
	// Runs the smoke tests of the automation framework. Steps that load modules run before this one.
	inline constexpr FStepId SmokeTests("SmokeTests");
	// Group: task graph, thread pools and io thread pool.
	inline constexpr FStepId Threads("Threads");
	// Group: determinism, compression, platform init, console variables, session and color list.
	inline constexpr FStepId Systems("Systems");
	// Group: named events, stats, error handling, log times, startup log, log thread and smoke tests.
	inline constexpr FStepId Diagnostics("Diagnostics");
	// Group: what every program gets. A program requires this and the steps of the features it uses.
	inline constexpr FStepId Program("Program");

	// CoreUObject steps
	inline constexpr FStepId CoreUObjectModule("CoreUObjectModule");
	// The UObject system initialized, with the Verse runtime and the package resource manager.
	inline constexpr FStepId CoreUObject("CoreUObject");
	// Native class registration closed. Steps that load modules with UObject classes run before this one.
	inline constexpr FStepId UObjectRegistration("UObjectRegistration");
	// Package loading gets its time each frame. An update step only, in its own table.
	inline constexpr FStepId AsyncLoading("AsyncLoading");
	// Unloads the modules at exit before the Verse runtime shuts down, for a program whose modules need it up to shut
	// down. Not part of CoreUObject: required by name.
	inline constexpr FStepId EarlyModuleUnload("EarlyModuleUnload");

	// Project and plugin steps
	// The project named on the command line set before Platform, and its project file loaded.
	inline constexpr FStepId Project("Project");
	inline constexpr FStepId PluginsDiscover("Plugins.Discover");
	// Plugins enabled, their config read and their content mounted.
	inline constexpr FStepId PluginsConfigure("Plugins.Configure");
	// The project and plugin modules of a loading phase. Each requires the phase before it.
	inline constexpr FStepId PluginsEarliestPossible("Plugins.EarliestPossible");
	inline constexpr FStepId PluginsPostConfigInit("Plugins.PostConfigInit");
	inline constexpr FStepId PluginsPostSplashScreen("Plugins.PostSplashScreen");
	inline constexpr FStepId PluginsPreEarlyLoadingScreen("Plugins.PreEarlyLoadingScreen");
	inline constexpr FStepId PluginsPreLoadingScreen("Plugins.PreLoadingScreen");
	inline constexpr FStepId PluginsPreDefault("Plugins.PreDefault");
	inline constexpr FStepId PluginsDefault("Plugins.Default");
	inline constexpr FStepId PluginsPostDefault("Plugins.PostDefault");
	inline constexpr FStepId PluginsPostEngineInit("Plugins.PostEngineInit");

	// Application steps
	// Publishes GError and GWarn of the platform application for Platform to set.
	inline constexpr FStepId OutputDevices("OutputDevices");
	// The pre-init of the platform application.
	inline constexpr FStepId Application("Application");
	// The log console window, shown with -log.
	inline constexpr FStepId LogConsole("LogConsole");
	inline constexpr FStepId LogConsoleSettings("LogConsoleSettings");
	inline constexpr FStepId ApplicationInit("ApplicationInit");
	inline constexpr FStepId ApplicationPostInit("ApplicationPostInit");

	// Window and rendering steps
	// FWindowSettings is published here. No step has this id.
	inline constexpr FStepId WindowSettings("WindowSettings");
	// The platform application that makes windows and delivers their messages.
	inline constexpr FStepId PlatformApplication("PlatformApplication");
	inline constexpr FStepId Window("Window");
	inline constexpr FStepId DynamicRHI("DynamicRHI");
	inline constexpr FStepId PipelineStateCache("PipelineStateCache");
	inline constexpr FStepId DynamicRHIPostInit("DynamicRHIPostInit");
	inline constexpr FStepId RenderingThread("RenderingThread");
	// The viewport of the window. Its update step clears and presents it.
	inline constexpr FStepId Viewport("Viewport");

	// Shader steps
	inline constexpr FStepId ShaderParametersMetadata("ShaderParametersMetadata");
	inline constexpr FStepId ShaderTypes("ShaderTypes");
	inline constexpr FStepId UniformBufferStructs("UniformBufferStructs");
	inline constexpr FStepId RenderUtils("RenderUtils");
	// The cooked shader code that the shader maps refer to.
	inline constexpr FStepId ShaderCodeLibrary("ShaderCodeLibrary");
	// The cooked global shader map.
	inline constexpr FStepId GlobalShaders("GlobalShaders");

	// Update only
	inline constexpr FStepId MemoryStats("MemoryStats");
	inline constexpr FStepId BeginFrame("BeginFrame");
	inline constexpr FStepId LogFlush("LogFlush");
	inline constexpr FStepId CoreTicker("CoreTicker");
	inline constexpr FStepId EndFrame("EndFrame");

	// Exit only
	// Shuts down the I/O dispatcher whether a step or the package loader created it.
	inline constexpr FStepId IoDispatcher("IoDispatcher");
	// Shuts down the virtualization system if a step or the program initialized it.
	inline constexpr FStepId Virtualization("Virtualization");
	inline constexpr FStepId Modules("Modules");
}
