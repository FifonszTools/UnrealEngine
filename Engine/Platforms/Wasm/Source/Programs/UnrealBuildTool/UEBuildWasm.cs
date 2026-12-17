// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Diagnostics.CodeAnalysis;
using System.Text;
using EpicGames.Core;
using Microsoft.Extensions.Logging;

namespace UnrealBuildTool
{
	public partial struct UnrealTargetPlatform
	{
		/// <summary>
		/// Wasm target platform
		/// </summary>
		[SuppressMessage("Usage", "CA2211:Non-constant fields should not be visible", Justification = "@TODO Make a get-only property; UAT script modules compiled against the field fail with MissingFieldException")]
		public static UnrealTargetPlatform Wasm = FindOrAddByName("Wasm");
	}

	public partial struct UnrealArch
	{
		/// <summary>
		/// 64-bit WebAssembly; lowered to 32-bit memory at link by default (WasmTargetRules.bLowerMemory64)
		/// </summary>
		[SuppressMessage("Usage", "CA2211:Non-constant fields should not be visible", Justification = "@TODO Make a get-only property; UAT script modules compiled against the field fail with MissingFieldException")]
		public static UnrealArch Wasm64 = FindOrAddByName("Wasm64", isX64: false);
	}

	class WasmPlatform : UEBuildPlatform
	{
		public WasmPlatform(WasmPlatformSDK inSDK, ILogger logger)
			: base(UnrealTargetPlatform.Wasm, inSDK, new UnrealArchitectureConfig(UnrealArch.Wasm64), logger)
		{
		}

		public override void ResetTarget(TargetRules target)
		{
			// Defaults set before the target's constructor, so a target can turn one back on
			target.bWithPerfCounters = false;
			target.bCompileRewindDebuggerSupport = false;
			target.bEnableTraceSecureConnection = false;
			target.bCompileChaosVisualDebuggerSupport = false;
			target.bCompileAsioSSLSupport = false;
			target.bCompileICU = target.WasmPlatform.bICU;
			ValidateTarget(target);
		}

		public override void ValidateTarget(TargetRules target)
		{
			base.ValidateTarget(target);

			target.OptimizationLevel = OptimizationMode.Speed;
			target.bCompileISPC = false;
			// ICU only on request (-WasmICU), and never for programs
			target.bCompileICU = target.WasmPlatform.bICU && target.Type != TargetType.Program;
			target.bCompileCEF3 = false;
			target.bWithLiveCoding = false;
			target.bUseAutoRTFMCompiler = false;
			target.bChainPCHs = false;
			// No forced allocator: operator new and delete go through FMemory, so engine memory accounting sees them
			target.StaticAllocator = StaticAllocatorType.None;
			target.bUsePCHFiles = true;
			if (!target.WasmPlatform.bAutomationTests)
			{
				target.bForceDisableAutomationTests = true;
			}
			target.LinkType = TargetLinkType.Monolithic;

			// Emscripten's clang is built without the static analyzer, so an analysis request becomes a non-unity compile without linking
			if (target.StaticAnalyzer is StaticAnalyzer.Default or StaticAnalyzer.ClangTidy)
			{
				target.StaticAnalyzer = StaticAnalyzer.None;
				target.bDisableLinking = true;
				target.bIgnoreBuildOutputs = true;
				target.bUseUnityBuild = false;
				if (target.bStaticAnalyzerIncludeGenerated)
				{
					target.bAlwaysUseUnityForGeneratedFiles = false;
				}
			}
		}

		public override void GetExternalBuildMetadata(FileReference? projectFile, StringBuilder metadata)
		{
			base.GetExternalBuildMetadata(projectFile, metadata);
			// A reused makefile restores the environment it was made with, so a new BINARYEN_CORES, or a new default after the
			// host's processor count changes, must invalidate it. Read at UBT's start, before the toolchain sets its default.
			string? binaryenCores = UnrealBuildTool.InitialEnvironment?["BINARYEN_CORES"] as string;
			metadata.AppendLine($"BINARYEN_CORES: {(String.IsNullOrEmpty(binaryenCores) ? "default " + WasmToolChain.DefaultBinaryenCores : binaryenCores)}");
		}

		public override bool CanUseXGE() => false;

		public override bool CanUseFASTBuild() => false;

		public override bool IsBuildProduct(string fileName, string[] namePrefixes, string[] nameSuffixes)
		{
			return IsBuildProductName(fileName, namePrefixes, nameSuffixes, ".js")
				|| IsBuildProductName(fileName, namePrefixes, nameSuffixes, ".wasm")
				|| IsBuildProductName(fileName, namePrefixes, nameSuffixes, ".symbols")
				|| IsBuildProductName(fileName, namePrefixes, nameSuffixes, ".psym")
				|| IsBuildProductName(fileName, namePrefixes, nameSuffixes, ".a");
		}

		public override string GetBinaryExtension(UEBuildBinaryType inBinaryType)
		{
			switch (inBinaryType)
			{
				case UEBuildBinaryType.Executable:
					return ".js";
				case UEBuildBinaryType.StaticLibrary:
					return ".a";
				case UEBuildBinaryType.DynamicLinkLibrary:
					return ".so"; // asked for names only: Wasm links monolithic binaries
			}
			return base.GetBinaryExtension(inBinaryType);
		}

		public override string[] GetDebugInfoExtensions(ReadOnlyTargetRules inTarget, UEBuildBinaryType inBinaryType)
		{
			return [];
		}

		public override bool ShouldCompileMonolithicBinary(UnrealTargetPlatform inPlatform) => true;

		public override bool ShouldCreateDebugInfo(ReadOnlyTargetRules target) => false;

		public override void ModifyModuleRulesForOtherPlatform(string moduleName, ModuleRules rules, ReadOnlyTargetRules target)
		{
			AddPlatformStaticShaders(target, rules,
				[
					new() { Name = "WEBGPU_MOBILE", Index = 42 }
				]
			);

			if (!IsPlatformAvailableForTarget(Platform, target, ignoreSDKCheck: true))
			{
				return;
			}

			if (target.Platform == UnrealTargetPlatform.Win64 ||
				target.Platform == UnrealTargetPlatform.Mac ||
				target.Platform == UnrealTargetPlatform.Linux)
			{
				bool buildShaderFormats = target.bForceBuildShaderFormats;
				if (!target.bBuildRequiresCookedData)
				{
					if (moduleName == "Engine")
					{
						if (target.bBuildDeveloperTools)
						{
							rules.DynamicallyLoadedModuleNames.Add("WasmTargetPlatform");
							rules.DynamicallyLoadedModuleNames.Add("WasmTargetPlatformSettings");
							rules.DynamicallyLoadedModuleNames.Add("WasmTargetPlatformControls");
						}
					}
					else if (moduleName == ShaderFormatAnchorModuleName)
					{
						if (buildShaderFormats || (target.bBuildDeveloperTools && target.Type != TargetType.Program))
						{
							rules.DynamicallyLoadedModuleNames.Add("WebGPUShaderFormat");
						}
					}
				}
			}

			if (moduleName == "UnrealEd")
			{
				rules.DynamicallyLoadedModuleNames.Add("WasmPlatformEditor");
			}

			// The x64 editor can run WebRHI on native Dawn (-PlatformRHI=Wasm), so RHI tests and captures run without a browser.
			// Dawn ships for x64 only.
			if (moduleName == "RHI" && target.Platform == UnrealTargetPlatform.Win64 && target.Architecture == UnrealArch.X64 && target.Type == TargetType.Editor)
			{
				rules.DynamicallyLoadedModuleNames.Add("WebRHI");
			}
		}

		public override void ModifyModuleRulesForActivePlatform(string moduleName, ModuleRules rules, ReadOnlyTargetRules target)
		{
			rules.PublicDefinitions.Add("PLATFORM_USE_SHOWFLAGS_ALWAYS_BITFIELD=0"); // show flags as bools
			rules.PublicDefinitions.Add("ALLOW_LQ_LIGHTMAPS=1");
			rules.PublicDefinitions.Add("ULANG_PLATFORM_WASM=1");

			rules.PublicDefinitions.Add("UE_USE_MALLOC_FILL_BYTES=0");
			rules.PublicDefinitions.Add("DISABLE_NONUFS_INI_WHEN_COOKED=1");

			if (moduleName == "Core")
			{
				rules.PublicDependencyModuleNames.Add("zlib");
			}
			else if (moduleName == "Engine")
			{
				rules.PrivateDependencyModuleNames.Add("zlib");
				rules.PrivateDependencyModuleNames.Add("UElibPNG");
				rules.PublicDependencyModuleNames.Add("UEOgg");
				rules.PublicDependencyModuleNames.Add("Vorbis");
			}
		}

		public override void SetUpEnvironment(ReadOnlyTargetRules target, CppCompileEnvironment compileEnvironment, LinkEnvironment linkEnvironment)
		{
			compileEnvironment.Definitions.Add("PLATFORM_WASM=1");
			compileEnvironment.Definitions.Add("UE_PLATFORM_WASM=1");
			compileEnvironment.Definitions.Add("PLATFORM_IS_EXTENSION=1");
			compileEnvironment.Definitions.Add("WASM_SSE_EMULATION=" + (target.WasmPlatform.bSseEmulation && target.WasmPlatform.bSimd128 ? "1" : "0"));
			compileEnvironment.Definitions.Add("WITH_CHAOS_VISUAL_DEBUGGER=0");

			compileEnvironment.Definitions.Add("UNICODE");
			compileEnvironment.Definitions.Add("_UNICODE");
			compileEnvironment.Definitions.Add("WITH_AUTOMATION_WORKER=0");
			compileEnvironment.Definitions.Add("WITH_OGGVORBIS=1");
			compileEnvironment.Definitions.Add("USE_SCENE_LOCK=0");
			compileEnvironment.Definitions.Add("WITH_COTF=0");
			compileEnvironment.Definitions.Add("WASMFS=1");
		}

		public override void AddExtraModules(ReadOnlyTargetRules target, List<string> extraModuleNames)
		{
			if (target.Type != TargetType.Program && target.bCompileAgainstEngine)
			{
				extraModuleNames.Add("WasmPlatformFeatures");
				extraModuleNames.Add("AudioMixerWebAudio");
			}
		}

		public override UEToolChain CreateToolChain(ReadOnlyTargetRules target)
		{
			return new WasmToolChain(target, Logger);
		}

		public override void Deploy(TargetReceipt receipt)
		{
		}
	}

	class WasmPlatformFactory : UEBuildPlatformFactory
	{
		public override UnrealTargetPlatform TargetPlatform => UnrealTargetPlatform.Wasm;

		public override void RegisterBuildPlatforms(ILogger logger)
		{
			UEBuildPlatform.RegisterBuildPlatform(new WasmPlatform(new WasmPlatformSDK(logger), logger), logger);
		}
	}
}
