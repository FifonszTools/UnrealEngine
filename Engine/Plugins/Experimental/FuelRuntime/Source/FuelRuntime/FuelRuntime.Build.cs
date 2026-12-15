// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

// Shared implementation of Fuel's startup, run-mode dispatch and MCP integration. A plugin
// (not an engine module) so it may depend on other plugins (ToolsetRegistry, MCP, EditorScripting...).
// Built as a DLL for the editor (runtime-loaded by UnrealEditor.exe -fuel after plugin
// discovery) and statically linked into the monolithic Fuel.exe. Keeping the plugin-
// dependent code here rather than in the Launch module / exe is what avoids load-time plugin imports
// on the executable - see FuelBoot.cpp.
public class FuelRuntime : ModuleRules
{
	public FuelRuntime(ReadOnlyTargetRules Target) : base(Target)
	{
		// Needed because FuelRuntime subscribes to FCoreUObjectDelegates::OnObjectConstructedOnGameThread which can be hit from transactions.
		AutoRTFM.DefaultMode = AutoRTFMMode.Enabled;

		PrivateDependencyModuleNames.AddRange(new string[]
		{
			"Core",
			"CoreUObject",
			"Engine",
			"EngineRuntime", // UE::EngineRuntime::LoadGlobalShaderMap
			"EngineSettings",
			"InputCore",
			"PhysicsCore",
			"UnrealEd",
			"EditorSubsystem",
			"Projects",
			"GameplayTags",
			"FuelRuntimeAPI",

			"AssetTools",
			"AssetRegistry",
			"DerivedDataCache",
			"EditorScriptingUtilities",
			"InterchangeImport",
			"AnimationDataController",
			"PropertyAccessEditor",

			"Sockets",
			"Networking",

			"SourceControl",
			"PerforceSourceControl",

			"HTTPServer",
			"Json",
			"JsonUtilities",
			"DeveloperSettings",
			"ModelContextProtocol",
			"ModelContextProtocolEngine",
			// ModelContextProtocolEditor owns the ToolsetRegistry->MCP bridge (meta-tools + adapter);
			// loaded at startup so Fuel no longer hand-rolls its own adapter/tool-search.
			"ModelContextProtocolEditor",
			// ToolsetRegistry provides the public UToolsetRegistry::RegisterToolsetClass API used by
			// FuelMcpIntegration; ToolsetRegistryEditor provides UToolsetLibrary (SetObjectProperties, ...)
			// used by FuelAssetToolset. ToolsetRegistryEngine (the GEngine-backed WorldContextObject
			// resolver) is intentionally NOT pulled in: Fuel is headless with no GEngine.
			// ToolsetCore provides IToolsetProvider/UToolsetProvider, named directly in
			// FuelStartup.cpp's UToolsetProvider::StaticClass() call.
			"ToolsetCore",
			"ToolsetRegistry",
			"ToolsetRegistryEditor",

			"ImageCore",
			"RenderCore",
			"RHI",
			"SlateCore",
		});

		// Header-only module interfaces reached through FModuleManager at runtime, never linked
		PrivateIncludePathModuleNames.AddRange(new string[]
		{
			"AutomationWorker",
			"PythonScriptPlugin",
		});

		// Include AutomationWorker in monolithic Fuel targets without linking it at startup in modular builds
		if (Target.Configuration != UnrealTargetConfiguration.Shipping)
		{
			DynamicallyLoadedModuleNames.Add("AutomationWorker");
		}
	}
}
