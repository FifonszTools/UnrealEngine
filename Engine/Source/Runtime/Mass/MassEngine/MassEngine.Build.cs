// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	public class MassEngine : ModuleRules
	{
		public MassEngine(ReadOnlyTargetRules Target) : base(Target)
		{
			PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

			bAllowUETypesInNamespaces = true;

			CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Warning;

			PublicDependencyModuleNames.AddRange(
				new string[] {
					"AudioExtensions",
					"Chaos",
					"Core",
					"CoreUObject",
					"Engine",
					"MassCore",
					"MassEntity",
					"MassSignals",
					"RenderCore",
					"RHI",
				}
			);

			PrivateDependencyModuleNames.AddRange(
				new string[] {
					"StateStream",
				}
			);

			// Tests read the light proxies Mass creates.
			PrivateIncludePathModuleNames.Add("Renderer");

			if (Target.bBuildEditor)
			{
				PrivateDependencyModuleNames.AddRange(
					new [] {
						"UnrealEd",
					}
				);
			}
		}
	}
}
