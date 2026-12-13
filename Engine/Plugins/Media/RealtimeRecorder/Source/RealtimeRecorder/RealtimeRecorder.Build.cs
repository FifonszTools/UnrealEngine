// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class RealtimeRecorder : ModuleRules
{
	public RealtimeRecorder(ReadOnlyTargetRules Target) : base(Target)
	{
		PublicDependencyModuleNames.AddRange(new string[]
		{
			"AsyncFunctionResult",
			"Core",
			"CoreUObject",
			"Engine",
			"RHI",
		});

		if (Target.Platform == UnrealTargetPlatform.Win64)
		{
			PrivateIncludePathModuleNames.Add("D3D11RHI");
			AddEngineThirdPartyPrivateStaticDependencies(Target, "DX11");
		}

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"AudioMixer",
			"AVCodecsCore",
			"AVCodecsCoreRHI",
			"MP4Muxer",
			"MP4Utilities",
			"PixelCapture",
			"RenderCore",
			"Renderer",
			"Slate",
			"SlateCore",
			"WebRTC", // libyuv for BGRA readback.
		});
	}
}
