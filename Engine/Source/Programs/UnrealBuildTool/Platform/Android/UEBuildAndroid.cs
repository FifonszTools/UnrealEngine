// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;
using EpicGames.SourceGenerators.Annotations;
using Microsoft.Extensions.Logging;

namespace UnrealBuildTool
{
#pragma warning disable IDE1006, SA1305 // Rules classes are used by Build.cs and Target.cs files, so their names can't change
	/// <summary>
	/// Android-specific target settings
	/// </summary>
	[ReadOnlyWrapper]
	public partial class AndroidTargetRules
	{
		/// <summary>
		/// Enables address sanitizer (ASan)
		/// </summary>
		[CommandLine("-EnableASan")]
		public bool bEnableAddressSanitizer { get; set; } = false;

		/// <summary>
		/// Enables HW address sanitizer (HWASan)
		/// </summary>
		[CommandLine("-EnableHWASan")]
		public bool bEnableHWAddressSanitizer { get; set; } = false;

		/// <summary>
		/// Enables thread sanitizer (TSan)
		/// </summary>
		//[CommandLine("-EnableTSan")]
		public bool bEnableThreadSanitizer { get; set; } = false;

		/// <summary>
		/// Enables undefined behavior sanitizer (UBSan)
		/// </summary>
		[CommandLine("-EnableUBSan")]
		public bool bEnableUndefinedBehaviorSanitizer { get; set; } = false;

		/// <summary>
		/// Enables minimal undefined behavior sanitizer (UBSan)
		/// </summary>
		[CommandLine("-EnableMinUBSan")]
		public bool bEnableMinimalUndefinedBehaviorSanitizer { get; set; } = false;

		/// <summary>
		/// Enables runtime ray tracing support.
		/// </summary>
		[ConfigFile(ConfigHierarchyType.Engine, "/Script/AndroidRuntimeSettings.AndroidRuntimeSettings")]
		public bool bEnableRayTracing { get; set; } = false;

		/// <summary>
		/// Enables the desktop renderer at SM5 feature level.
		/// </summary>
		[ConfigFile(ConfigHierarchyType.Engine, "/Script/AndroidRuntimeSettings.AndroidRuntimeSettings")]
		public bool bSupportsVulkanSM5 { get; set; } = false;

		/// <summary>
		/// Enables the desktop renderer at SM6 feature level.
		/// </summary>
		[ConfigFile(ConfigHierarchyType.Engine, "/Script/AndroidRuntimeSettings.AndroidRuntimeSettings")]
		public bool bSupportsVulkanSM6 { get; set; } = false;

		/// <summary>
		/// Enables ASIS plugin and STANDALONE support.
		/// </summary>
		[ConfigFile(ConfigHierarchyType.Engine, "/Script/AndroidSingleInstanceServiceEditor.AndroidSingleInstanceServiceRuntimeSettings")]
		public bool bEnableASISPlugin { get; set; } = false;
	}
#pragma warning restore IDE1006, SA1305

	class AndroidArchitectureConfig : UnrealArchitectureConfig
	{
		public AndroidArchitectureConfig()
			: base(UnrealArchitectureMode.SingleTargetLinkSeparately, [UnrealArch.Arm64, UnrealArch.X64])
		{
		}

		public override UnrealArchitectures ActiveArchitectures(FileReference? projectFile, string? targetName) => GetProjectArchitectures(projectFile);

		public override string GetFolderNameForArchitecture(UnrealArch architecture)
		{
			return architecture == UnrealArch.Arm64 ? "a" : "x";
		}

		private static readonly Dictionary<string, UnrealArchitectures> s_projectArchitectureCache = [];
		private static UnrealArchitectures GetProjectArchitectures(FileReference? projectFile)
		{
			string key = projectFile?.FullName ?? String.Empty;
			lock (s_projectArchitectureCache)
			{
				if (s_projectArchitectureCache.TryGetValue(key, out UnrealArchitectures? cachedArches))
				{
					return cachedArches;
				}
			}

			List<string> activeArches = [];

			// look in ini settings for what platforms to compile for
			ConfigHierarchy ini = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, DirectoryReference.FromFile(projectFile), UnrealTargetPlatform.Android);
			bool build;
			bool unsupportedBinaryBuildArch = false;

			if (ini.GetBool("/Script/AndroidRuntimeSettings.AndroidRuntimeSettings", "bBuildForArm64", out build) && build)
			{
				activeArches.Add("arm64");
			}
			if (ini.GetBool("/Script/AndroidRuntimeSettings.AndroidRuntimeSettings", "bBuildForx8664", out build) && build)
			{
				activeArches.Add("x64");
			}

			// we expect one to be specified
			if (activeArches.Count == 0)
			{
				if (unsupportedBinaryBuildArch)
				{
					throw new BuildException("Only architectures unsupported by binary-only engine selected.");
				}
				else
				{
					throw new BuildException("At least one architecture must be specified in Android project settings.");
				}
			}

			UnrealArchitectures result = new(activeArches);
			lock (s_projectArchitectureCache)
			{
				s_projectArchitectureCache.TryAdd(key, result);
			}
			return result;
		}
	}

	class AndroidPlatform : UEBuildPlatform
	{
		readonly UEBuildPlatformSDK _sdk;

		protected override bool PGOImpliesLTCG => false;

		public AndroidPlatform(UnrealTargetPlatform inTargetPlatform, UEBuildPlatformSDK inSDK, ILogger inLogger)
			: base(inTargetPlatform, inSDK, new AndroidArchitectureConfig(), inLogger)
		{
			_sdk = inSDK;
		}

		public AndroidPlatform(AndroidPlatformSDK inSDK, ILogger inLogger) : this(UnrealTargetPlatform.Android, inSDK, inLogger)
		{
		}

		public override void ResetTarget(TargetRules target)
		{
			ValidateTarget(target);

			target.bDeployAfterCompile = true;
		}

		public override void ValidateTarget(TargetRules target)
		{
			base.ValidateTarget(target);

			if (!String.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("CLANG_STATIC_ANALYZER_MODE")))
			{
				target.StaticAnalyzer = StaticAnalyzer.Default;
				target.StaticAnalyzerOutputType = (Environment.GetEnvironmentVariable("CLANG_ANALYZER_OUTPUT")?.Contains("html", StringComparison.OrdinalIgnoreCase) == true) ? StaticAnalyzerOutputType.Html : StaticAnalyzerOutputType.Text;
				target.StaticAnalyzerMode = String.Equals(Environment.GetEnvironmentVariable("CLANG_STATIC_ANALYZER_MODE"), "shallow", StringComparison.OrdinalIgnoreCase) ? StaticAnalyzerMode.Shallow : StaticAnalyzerMode.Deep;
			}
			else if (target.StaticAnalyzer == StaticAnalyzer.Clang)
			{
				target.StaticAnalyzer = StaticAnalyzer.Default;
			}

			// Disable linking and ignore build outputs if we're using a static analyzer
			if (target.StaticAnalyzer is StaticAnalyzer.Default or StaticAnalyzer.ClangTidy)
			{
				target.bDisableLinking = true;
				target.bIgnoreBuildOutputs = true;

				// Clang static analysis requires non unity builds
				target.bUseUnityBuild = false;
				if (target.bStaticAnalyzerIncludeGenerated)
				{
					target.bAlwaysUseUnityForGeneratedFiles = false;
				}
			}

			target.bCompileRecast = true;
			target.bCompileISPC = true;

			if (target.StaticAllocator == StaticAllocatorType.None)
			{
				target.StaticAllocator = StaticAllocatorType.Binned3;
			}
			if (target.AndroidPlatform.bEnableAddressSanitizer || target.AndroidPlatform.bEnableHWAddressSanitizer)
			{
				target.StaticAllocator = StaticAllocatorType.Ansi;
			}
		}

		public override bool CanUseXGE()
		{
			// Disable when building on Linux
			return BuildHostPlatform.Current.Platform != UnrealTargetPlatform.Linux;
		}

		/// <inheritdoc/>
		public override VCProjectFileFormat GetRequiredVisualStudioVersion()
		{
			IEnumerable<VisualStudioInstallation> installations = MicrosoftPlatformSDK.FindVisualStudioInstallations(Logger);

			Version? version = installations
				.SelectMany(x => x.Packages.Where(x => x.Key.StartsWith("Component.GoogleAndroid", StringComparison.Ordinal)).Select(x => x.Value.Version))
				.Max();

			if (version != null && version < GetVersionRequiredForVisualStudio(VCProjectFileFormat.VisualStudio2026))
			{
				return VCProjectFileFormat.VisualStudio2022;
			}

			return VCProjectFileFormat.Default;
		}

		/// <inheritdoc/>
		public override Version GetVersionRequiredForVisualStudio(VCProjectFileFormat format)
		{
			return format >= VCProjectFileFormat.VisualStudio2026
				? new Version(26, 1, 102)
				: new Version();
		}

		public override bool IsBuildProduct(string fileName, string[] namePrefixes, string[] nameSuffixes)
		{
			return IsBuildProductWithArch(fileName, namePrefixes, nameSuffixes, ".so")
				|| IsBuildProductWithArch(fileName, namePrefixes, nameSuffixes, ".apk")
				|| IsBuildProductWithArch(fileName, namePrefixes, nameSuffixes, ".a");
		}

		static bool IsBuildProductWithArch(string name, string[] namePrefixes, string[] nameSuffixes, string extension)
		{
			// Strip off the extension, then a CPU suffix, before testing whether it matches a build product name.
			if (name.EndsWith(extension, StringComparison.InvariantCultureIgnoreCase))
			{
				int extensionEndIdx = name.Length - extension.Length;
				foreach (string cpuSuffix in AndroidToolChain.AllCpuSuffixes.Values)
				{
					int cpuIdx = extensionEndIdx - cpuSuffix.Length;
					if (cpuIdx > 0 && String.Compare(name, cpuIdx, cpuSuffix, 0, cpuSuffix.Length, StringComparison.OrdinalIgnoreCase) == 0)
					{
						return IsBuildProductName(name, 0, cpuIdx, namePrefixes, nameSuffixes);
					}
				}
			}
			return false;
		}

		public override string GetBinaryExtension(UEBuildBinaryType inBinaryType)
		{
			switch (inBinaryType)
			{
				case UEBuildBinaryType.DynamicLinkLibrary:
					return ".so";
				case UEBuildBinaryType.Executable:
					return ".so";
				case UEBuildBinaryType.StaticLibrary:
					return ".a";
			}
			return base.GetBinaryExtension(inBinaryType);
		}

		public override string[] GetDebugInfoExtensions(ReadOnlyTargetRules inTarget, UEBuildBinaryType inBinaryType)
		{
			return [];
		}

		public override void FindAdditionalBuildProductsToClean(ReadOnlyTargetRules target, List<FileReference> filesToDelete, List<DirectoryReference> directoriesToDelete)
		{
			base.FindAdditionalBuildProductsToClean(target, filesToDelete, directoriesToDelete);

			if (target.ProjectFile != null)
			{
				directoriesToDelete.Add(DirectoryReference.Combine(DirectoryReference.FromFile(target.ProjectFile), "Intermediate", "Android"));
			}
		}

		public override bool HasDefaultBuildConfig(UnrealTargetPlatform platform, DirectoryReference projectPath)
		{
			string[] boolKeys = [
				"bBuildForArm64", "bBuildForX8664",
				"bBuildForES31", "bBuildWithHiddenSymbolVisibility", "bSaveSymbols", 
				"bSupportsVulkan", "bSupportsVulkanSM5", "bSupportsVulkanSM6"
			];
			string[] stringKeys = [
				"NDKAPILevelOverride"
			];

			// look up Android specific settings
			if (!DoProjectSettingsMatchDefault(platform, projectPath, "/Script/AndroidRuntimeSettings.AndroidRuntimeSettings",
				boolKeys, null, stringKeys))
			{
				return false;
			}

			// check the base settings
			return base.HasDefaultBuildConfig(platform, projectPath);
		}

		public override bool ShouldCompileMonolithicBinary(UnrealTargetPlatform inPlatform)
		{
			// This platform currently always compiles monolithic
			return true;
		}

		/// <summary>
		/// Modify the rules for a newly created module, where the target is a different host platform.
		/// This is not required - but allows for hiding details of a particular platform.
		/// </summary>
		/// <param name="moduleName">The name of the module</param>
		/// <param name="rules">The module rules</param>
		/// <param name="target">The target being build</param>
		public override void ModifyModuleRulesForOtherPlatform(string moduleName, ModuleRules rules, ReadOnlyTargetRules target)
		{
			// don't do any target platform stuff if not available for host and opted in
			// do not require SDK to build it since we don't necessarily need it for editor building
			if (!UEBuildPlatform.IsPlatformAvailableForTarget(Platform, target, ignoreSDKCheck: true))
			{
				return;
			}

			if ((target.Platform == UnrealTargetPlatform.Win64) || (target.Platform == UnrealTargetPlatform.Mac) || (target.Platform == UnrealTargetPlatform.Linux))
			{
				bool buildShaderFormats = target.bForceBuildShaderFormats;
				if (!target.bBuildRequiresCookedData && target.bBuildDeveloperTools)
				{
					if (moduleName == "Engine")
					{
						rules.DynamicallyLoadedModuleNames.Add("AndroidTargetPlatform");
						rules.DynamicallyLoadedModuleNames.Add("AndroidTargetPlatformSettings");
						rules.DynamicallyLoadedModuleNames.Add("AndroidTargetPlatformControls");
					}
					else if (moduleName == "TargetPlatform")
					{
						buildShaderFormats = true;
						rules.DynamicallyLoadedModuleNames.Add("TextureFormatOodle");
						rules.DynamicallyLoadedModuleNames.Add("TextureFormatASTC");
						rules.DynamicallyLoadedModuleNames.Add("TextureFormatETC2");  // ETC2 
						//Rules.DynamicallyLoadedModuleNames.Add("AudioFormatADPCM");	//@todo android: android audio
					}
				}

				// allow standalone tools to use targetplatform modules, without needing Engine
				if (moduleName == "TargetPlatform")
				{
					if (target.bForceBuildTargetPlatforms)
					{
						rules.DynamicallyLoadedModuleNames.Add("AndroidTargetPlatform");
						rules.DynamicallyLoadedModuleNames.Add("AndroidTargetPlatformSettings");
						rules.DynamicallyLoadedModuleNames.Add("AndroidTargetPlatformControls");
					}

					if (buildShaderFormats)
					{
						//Rules.DynamicallyLoadedModuleNames.Add("ShaderFormatAndroid");		//@todo android: ShaderFormatAndroid
					}
				}

				if (moduleName == CookerLaunchModuleName && target.Platform == UnrealTargetPlatform.Win64)
				{
					rules.DynamicallyLoadedModuleNames.Add("AndroidTargetPlatformSettings");
					rules.DynamicallyLoadedModuleNames.Add("AndroidTargetPlatformControls");
					rules.DynamicallyLoadedModuleNames.Add("AndroidTargetPlatform");
					rules.DynamicallyLoadedModuleNames.Add("VulkanShaderFormat");
					rules.DynamicallyLoadedModuleNames.Add("ShaderFormatOpenGL");
					rules.DynamicallyLoadedModuleNames.Add("TextureFormatASTC");
					rules.DynamicallyLoadedModuleNames.Add("TextureFormatETC2");
				}

				if (moduleName == "UnrealEd")
				{
					rules.DynamicallyLoadedModuleNames.Add("AndroidPlatformEditor");
				}
			}
		}

		public override List<FileReference> FinalizeBinaryPaths(FileReference binaryName, FileReference? projectFile, ReadOnlyTargetRules target)
		{
			// make multiple output binaries
			List<FileReference> allBinaries = [];
			foreach (UnrealArch architecture in target.Architectures.Architectures)
			{
				string binaryPath;
				if (target.bShouldCompileAsDLL)
				{
					binaryPath = Path.Combine(binaryName.Directory.FullName, target.Configuration.ToString(), "libUnreal.so");
				}
				else
				{
					binaryPath = AndroidToolChain.InlineArchName(binaryName.FullName, architecture);
				}

				allBinaries.Add(new FileReference(binaryPath));
			}

			return allBinaries;
		}

		public override void AddExtraModules(ReadOnlyTargetRules target, List<string> platformExtraModules)
		{
			if (target.Type != TargetType.Program)
			{
				platformExtraModules.Add("VulkanRHI");
			}
		}

		/// <summary>
		/// Modify the rules for a newly created module, in a target that's being built for this platform.
		/// This is not required - but allows for hiding details of a particular platform.
		/// </summary>
		/// <param name="moduleName">The name of the module</param>
		/// <param name="rules">The module rules</param>
		/// <param name="target">The target being build</param>
		public override void ModifyModuleRulesForActivePlatform(string moduleName, ModuleRules rules, ReadOnlyTargetRules target)
		{
			if (target.StaticAnalyzer is StaticAnalyzer.Default or StaticAnalyzer.ClangTidy)
			{
				rules.StaticAnalyzerDisabledCheckers.UnionWith(["nullability.NullPassedToNonnull"]);
			}
		}

		public static bool IsAsisEnabled(ReadOnlyTargetRules target)
		{
			return target.AndroidPlatform.bEnableASISPlugin;
		}

		public virtual void SetUpSpecificEnvironment(ReadOnlyTargetRules target, CppCompileEnvironment compileEnvironment, LinkEnvironment linkEnvironment, ILogger logger)
		{
			string ndkPath = Environment.GetEnvironmentVariable("NDKROOT")!;
			ndkPath = ndkPath.Replace("\"", "", StringComparison.Ordinal);

			// There's some conspicuous static initialization that sets the Clang version
			_ = new AndroidToolChain(target.ProjectFile, logger);

			// figure out the NDK version
			string? ndkToolchainVersion = _sdk.GetInstalledVersion();
			ulong ndkVersionInt;
			_sdk.TryConvertVersionToInt(ndkToolchainVersion, out ndkVersionInt);

			// PLATFORM_ANDROID_NDK_VERSION is in the form 150100, where 15 is major version, 01 is the letter (1 is 'a'), 00 indicates beta revision if letter is 00
			compileEnvironment.Definitions.Add(String.Format("PLATFORM_ANDROID_NDK_VERSION={0}", ndkVersionInt));

			logger.LogInformation("NDK toolchain: {Version}, NDK version: {NdkVersion}, ClangVersion: {ClangVersion}", ndkToolchainVersion, ndkVersionInt, AndroidToolChain.GetClangVersionString());

			compileEnvironment.Definitions.Add("PLATFORM_DESKTOP=0");
			compileEnvironment.Definitions.Add("PLATFORM_CAN_SUPPORT_EDITORONLY_DATA=0");

			compileEnvironment.Definitions.Add("WITH_OGGVORBIS=1");

			compileEnvironment.Definitions.Add("UNICODE");
			compileEnvironment.Definitions.Add("_UNICODE");

			compileEnvironment.Definitions.Add("PLATFORM_ANDROID=1");
			compileEnvironment.Definitions.Add("UE_PLATFORM_ANDROID=1");
			compileEnvironment.Definitions.Add("ANDROID=1");

			compileEnvironment.Definitions.Add("WITH_EDITOR=0");
			compileEnvironment.Definitions.Add("USE_NULL_RHI=0");

			DirectoryReference ndkDir = new(ndkPath);
			//CompileEnvironment.SystemIncludePaths.Add(DirectoryReference.Combine(NdkDir, "sources/cxx-stl/llvm-libc++/include"));

			// the toolchain will actually filter these out
			linkEnvironment.SystemLibraryPaths.Add(DirectoryReference.Combine(ndkDir, "sources/cxx-stl/llvm-libc++/libs/arm64-v8a"));
			linkEnvironment.SystemLibraryPaths.Add(DirectoryReference.Combine(ndkDir, "sources/cxx-stl/llvm-libc++/libs/x86_64"));

			// Engine glue header first so every #include <android_native_app_glue.h> (engine, plugins, licensee code) gets the
			// engine extensions; it #include_next's the NDK header, so the NDK directory must stay on the path after it.
			compileEnvironment.SystemIncludePaths.Add(DirectoryReference.Combine(UnrealBuildBase.Unreal.EngineSourceDirectory, "Runtime", "Launch", "Public", "Android", "NativeAppGlue"));
			compileEnvironment.SystemIncludePaths.Add(DirectoryReference.Combine(ndkDir, "sources/android/native_app_glue"));
			compileEnvironment.SystemIncludePaths.Add(DirectoryReference.Combine(ndkDir, "sources/android/cpufeatures"));

			//@TODO: Tegra Gfx Debugger - standardize locations - for now, change the hardcoded paths and force this to return true to test
			if (UseTegraGraphicsDebugger(target))
			{
				//LinkEnvironment.LibraryPaths.Add("ThirdParty/NVIDIA/TegraGfxDebugger");
				//LinkEnvironment.LibraryPaths.Add("F:/NVPACK/android-kk-egl-t124-a32/stub");
				//LinkEnvironment.AdditionalLibraries.Add("Nvidia_gfx_debugger_stub");
			}

			if (!UseTegraGraphicsDebugger(target))
			{
				linkEnvironment.SystemLibraries.Add("GLESv3");
				linkEnvironment.SystemLibraries.Add("EGL");
			}
			linkEnvironment.SystemLibraries.Add("android");
			linkEnvironment.SystemLibraries.Add("OpenSLES");
		}

		public override void SetUpEnvironment(ReadOnlyTargetRules target, CppCompileEnvironment compileEnvironment, LinkEnvironment linkEnvironment)
		{

			compileEnvironment.Definitions.Add("PLATFORM_DESKTOP=0");
			compileEnvironment.Definitions.Add("PLATFORM_CAN_SUPPORT_EDITORONLY_DATA=0");

			compileEnvironment.Definitions.Add("WITH_OGGVORBIS=1");

			compileEnvironment.Definitions.Add("UNICODE");
			compileEnvironment.Definitions.Add("_UNICODE");

			compileEnvironment.Definitions.Add("PLATFORM_ANDROID=1");
			compileEnvironment.Definitions.Add("UE_PLATFORM_ANDROID=1");
			compileEnvironment.Definitions.Add("ANDROID=1");

			compileEnvironment.Definitions.Add("WITH_EDITOR=0");
			compileEnvironment.Definitions.Add("USE_NULL_RHI=0");

			if (target.AndroidPlatform.bEnableRayTracing && (target.AndroidPlatform.bSupportsVulkanSM5 || target.AndroidPlatform.bSupportsVulkanSM6))
			{
				Logger.LogInformation("Compiling with ray tracing enabled");
				compileEnvironment.Definitions.Add("RHI_RAYTRACING=1");
			}

			if (target.AndroidPlatform.bEnableASISPlugin)
			{
				Logger.LogInformation("Compiling with USE_ANDROID_STANDALONE");
				compileEnvironment.Definitions.Add("USE_ANDROID_STANDALONE=1");

				Logger.LogInformation("Compiling with USE_ANDROID_ALTERNATIVE_SUSPEND");
				compileEnvironment.Definitions.Add("USE_ANDROID_ALTERNATIVE_SUSPEND=1");
			}

			compileEnvironment.Definitions.Add("INT64_T_TYPES_NOT_LONG_LONG=1");

			SetUpSpecificEnvironment(target, compileEnvironment, linkEnvironment, Logger);

			// deliberately not linking stl or stdc++ here (c++_shared is default)
			linkEnvironment.SystemLibraries.Add("c");
			linkEnvironment.SystemLibraries.Add("dl");
			linkEnvironment.SystemLibraries.Add("log");
			linkEnvironment.SystemLibraries.Add("m");
			linkEnvironment.SystemLibraries.Add("z");
			linkEnvironment.SystemLibraries.Add("atomic");
		}

		private static bool UseTegraGraphicsDebugger(ReadOnlyTargetRules _)
		{
			// Disable for now
			return false;
		}

		public override bool ShouldCreateDebugInfo(ReadOnlyTargetRules target)
		{
			switch (target.Configuration)
			{
				case UnrealTargetConfiguration.Development:
				case UnrealTargetConfiguration.Shipping:
				case UnrealTargetConfiguration.Test:
				case UnrealTargetConfiguration.Debug:
				default:
					return true;
			}
		}

		public static ClangToolChainOptions CreateToolChainOptions(IReadOnlyAndroidTargetRules targetRules)
		{
			ClangToolChainOptions options = ClangToolChainOptions.None;
			if (targetRules.bEnableAddressSanitizer)
			{
				options |= ClangToolChainOptions.EnableAddressSanitizer;
			}
			else if (targetRules.bEnableHWAddressSanitizer)
			{
				options |= ClangToolChainOptions.EnableHWAddressSanitizer;
			}
			if (targetRules.bEnableThreadSanitizer)
			{
				options |= ClangToolChainOptions.EnableThreadSanitizer;
			}
			if (targetRules.bEnableUndefinedBehaviorSanitizer)
			{
				options |= ClangToolChainOptions.EnableUndefinedBehaviorSanitizer;
			}
			else if (targetRules.bEnableMinimalUndefinedBehaviorSanitizer)
			{
				options |= ClangToolChainOptions.EnableMinimalUndefinedBehaviorSanitizer;
			}

			return options;
		}

		public override UEToolChain CreateToolChain(ReadOnlyTargetRules target)
		{
			ClangToolChainOptions options = CreateToolChainOptions(target.AndroidPlatform);
			if (target.bAllowLTCG && target.bPreferThinLTO)
			{
				options |= ClangToolChainOptions.EnableThinLTO;
			}
			if (AndroidToolChain.CompressDebugSymbols(target.ProjectFile))
			{
				options |= ClangToolChainOptions.CompressDebugFile;
			}
			if (!AndroidToolChain.DisableFunctionDataSections(target.ProjectFile))
			{
				options |= ClangToolChainOptions.EnableDeadStripping;
			}
			return new AndroidToolChain(target.ProjectFile, options, Logger);
		}
		public virtual UEToolChain CreateTempToolChainForProject(FileReference? projectFile)
		{
			AndroidTargetRules targetRules = new();
			new CommandLineArguments(Environment.GetCommandLineArgs()).ApplyTo(targetRules, Logger);
			ClangToolChainOptions options = CreateToolChainOptions(targetRules);
			return new AndroidToolChain(projectFile, options, Logger);
		}

		/// <inheritdoc/>
		public override void Deploy(TargetReceipt receipt)
		{
			// do not package data if building via UBT.
			FileReference? projectFile = receipt.ProjectFile;
			if (projectFile == null)
			{
				Utils.TryParseProjectFileArgument(new CommandLineArguments(Environment.GetCommandLineArgs()), Logger, out projectFile, markArgumentAsUsed: false);
				if (projectFile != null)
				{
					Logger.LogInformation("Deploy: receipt has no ProjectFile; recovered {ProjectFile} from command line.", projectFile);
				}
			}

			new UEDeployAndroid(projectFile, false, Logger).PrepTargetForDeployment(receipt);
		}
	}

	class AndroidPlatformFactory : UEBuildPlatformFactory
	{
		public override UnrealTargetPlatform TargetPlatform => UnrealTargetPlatform.Android;

		public override void RegisterBuildPlatforms(ILogger logger)
		{
			AndroidPlatformSDK sdk = new(logger);

			// Register this build platform
			UEBuildPlatform.RegisterBuildPlatform(new AndroidPlatform(sdk, logger), logger);
			UEBuildPlatform.RegisterPlatformWithGroup(UnrealTargetPlatform.Android, UnrealPlatformGroup.Android);
			UEBuildPlatform.RegisterPlatformWithGroup(UnrealTargetPlatform.Android, UnrealPlatformGroup.ThirtyHz);
		}
	}
}