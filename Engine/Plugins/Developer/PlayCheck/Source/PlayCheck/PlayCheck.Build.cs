// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class PlayCheck : ModuleRules
{
	public PlayCheck(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = PCHUsageMode.UseExplicitOrSharedPCHs;
		IWYUSupport = IWYUSupport.Full;

		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				// Pawn puppeting drives the project's own input bindings through Enhanced Input injection.
				"EnhancedInput",
				"InputCore",
				// PlayCheckOverlayRegistry.h records each hidden overlay's EVisibility.
				"SlateCore",
				// PlayCheckSessionPreset.h: UPlayCheckSessionPreset, the per-user preset applied on Play, is a UDeveloperSettings.
				"DeveloperSettings",
				// GetPlayWorld, FindViewingPlayerController and the console parsers live there, shared with the scene tools; and
				// PlayCheckBurstManager.h's log summary is PlayCheckScene's FLogTally, so it is public.
				"PlayCheckScene",
			}
		);

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"Projects",
				"Json",
				// Session control: the desktop's monitors and DPI, and whether the editor renders off screen.
				"ApplicationCore",
				// Native contact-sheet composition: decode frame PNGs, downsample, blit, re-encode.
				"ImageWrapper",
				"ImageCore",
				// Realtime path: the present hook lives on the Slate renderer, and the editor-throttle
				// override consults Slate's throttle manager.
				"Slate",
				// Realtime path: backbuffer readback + render commands, and the hardware H.264 encoder.
				"RHI",
				"RenderCore",
				"AVCodecsCore",
				"AVCodecsCoreRHI",
				"RealtimeRecorder",
				// The input display burned into saved frames and the anti-aliased stamp glyphs are rendered offscreen
				// through FWidgetRenderer.
				"UMG",
			}
		);

		// The mp4 encoder and the realtime muxer write through Media Foundation. Delay-loaded so the module
		// still loads where it is absent (Windows N, Server without the feature); IsPlayCheckMediaFoundationAvailable
		// gates every call. mfuuid is GUIDs only, with no DLL.
		if (Target.Platform.IsInGroup(UnrealPlatformGroup.Windows))
		{
			PublicSystemLibraries.AddRange(new string[] { "mfplat.lib", "mfreadwrite.lib", "mfuuid.lib", "mf.lib" });
			PublicDelayLoadDLLs.AddRange(new string[] { "mfplat.dll", "mfreadwrite.dll", "mf.dll" });
		}

		// UE6 lets a UFUNCTION return a UAsyncFunctionResult that Python awaits natively, and the capture
		// subsystem returns one from CaptureAsync. The module does not exist before 6.0;
		// the header and source blocks that use it are gated on UE_VERSION_NEWER_THAN_OR_EQUAL(6, 0, 0),
		// which UHT evaluates too.
		if (Target.Version.MajorVersion >= 6)
		{
			PublicDependencyModuleNames.Add("AsyncFunctionResult");
		}

		// Editor-only: the capture opts out of the editor's CPU throttling for its duration so a
		// backgrounded editor still renders at full speed, which needs UEditorEngine.
		if (Target.Type == TargetType.Editor)
		{
			PrivateDependencyModuleNames.Add("UnrealEd");
			// StartSession plays its first client in the active level viewport when asked to.
			PrivateDependencyModuleNames.Add("LevelEditor");
		}
	}
}
