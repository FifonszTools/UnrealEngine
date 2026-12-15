// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Concurrent;
using System.Text.RegularExpressions;
using EpicGames.Core;
using Microsoft.Extensions.Logging;
using UnrealBuildBase;

namespace UnrealBuildTool
{
	/// <summary>
	/// Common option flags for the Clang toolchains.
	/// Usage of these flags is currently inconsistent between various toolchains.
	/// </summary>
	[Flags]
	enum ClangToolChainOptions
	{
		/// <summary>
		/// No custom options
		/// </summary>
		None = 0,

		/// <summary>
		/// Enable address sanitizer
		/// </summary>
		EnableAddressSanitizer = 1 << 0,

		/// <summary>
		/// Enable hardware address sanitizer
		/// </summary>
		EnableHWAddressSanitizer = 1 << 1,

		/// <summary>
		/// Enable thread sanitizer
		/// </summary>
		EnableThreadSanitizer = 1 << 2,

		/// <summary>
		/// Enable undefined behavior sanitizer
		/// </summary>
		EnableUndefinedBehaviorSanitizer = 1 << 3,

		/// <summary>
		/// Enable minimal undefined behavior sanitizer
		/// </summary>
		EnableMinimalUndefinedBehaviorSanitizer = 1 << 4,

		/// <summary>
		/// Enable memory sanitizer
		/// </summary>
		EnableMemorySanitizer = 1 << 5,

		/// <summary>
		/// Enable AutoRTFM sanitizer
		/// </summary>
		EnableAutoRTFMSanitizer = 1 << 6,
		
		/// <summary>
		/// Enable Shared library for the Sanitizers otherwise defaults to Statically linked
		/// </summary>
		EnableSharedSanitizer = 1 << 7,

		/// <summary>
		/// Enables link time optimization (LTO). Link times will significantly increase.
		/// </summary>
		EnableLinkTimeOptimization = 1 << 8,

		/// <summary>
		/// Enable thin LTO
		/// </summary>
		EnableThinLTO = 1 << 9,

		/// <summary>
		/// Enable thin LTO
		/// </summary>
		ThinLTODistributed = 1 << 10,

		/// <summary>
		/// Enable tuning of debug info for LLDB
		/// </summary>
		TuneDebugInfoForLLDB = 1 << 11,

		/// <summary>
		/// Whether or not to preserve the portable symbol file produced by dump_syms
		/// </summary>
		PreservePSYM = 1 << 12,

		/// <summary>
		/// (Apple toolchains) Whether we're outputting a dylib instead of an executable
		/// </summary>
		OutputDylib = 1 << 13,

		/// <summary>
		/// Enables the creation of custom symbol files used for runtime symbol resolution.
		/// </summary>
		GenerateSymbols = 1 << 14,

		/// <summary>
		/// Enables dead code/data stripping.
		/// </summary>
		EnableDeadStripping = 1 << 15,

		/// <summary>
		/// Indicates that the target is a moduler build i.e. Target.LinkType == TargetLinkType.Modular
		/// </summary>
		ModularBuild = 1 << 16,

		/// <summary>
		/// Disable Dump Syms step for faster iteration
		/// </summary>
		DisableDumpSyms = 1 << 17,

		/// <summary>
		/// Indicates that the AutoRTFM Clang compiler should be used instead of the standard clang compiler
		/// </summary>
		UseAutoRTFMCompiler = 1 << 18,

		/// <summary>
		/// Enable LibFuzzer
		/// </summary>
		EnableLibFuzzer = 1 << 19,

		/// <summary>
		/// Modify code generation to help with debugging optimized builds e.g. by extending lifetimes of local variables.
		/// It may slightly reduce performance. Thus, it's meant to be used during development only.
		/// Supported only on some platforms.
		/// </summary>
		OptimizeForDebugging = 1 << 20,

		/// <summary>
		/// Enables compressing the debug sections if the platform supports this
		/// </summary>
		CompressDebugFile = 1 << 21,

		/// <summary>
		/// Disable Symbol stripping, for use when an external part of the build pipeline requires symbols to be present
		/// and will strip them in a later step
		/// </summary>
		DisableStripSymbols = 1 << 22,

		/// <summary>
		/// If specified along with -PGOProfile or -PGOOptimize, use sample-based PGO instead of instrumented.
		/// </summary>
		SampleBasedPGO = 1 << 23,

		/// <summary>
		/// Generate 64-bit DWARF. 32-bit DWARF offsets limit each linked debug section to 4 GiB.
		/// </summary>
		UseDwarf64 = 1 << 24,
	}

	internal abstract partial class ClangToolChain : ISPCToolChain
	{
		protected partial class ClangToolChainInfo
		{
			protected ILogger Logger { get; init; }
			public DirectoryReference? BasePath { get; init; }
			public FileReference Clang { get; init; }
			public FileReference Archiver { get; init; }

			/// <summary>
			/// EpicClang build id that distinguishes builds reporting the same ClangVersion, folded into the cache keys, or null for other compilers.
			/// </summary>
			public string? CompilerBuildId { get; set; }

			public Version ClangVersion => _lazyClangVersion.Value;
			public string ClangVersionString => _lazyClangVersionString.Value;
			public string ArchiverVersionString => _lazyArchiverVersionString.Value;
			public HashSet<string> ValidAnalyzerCheckers => _lazyValidAnalyzerCheckers.Value;

			readonly Lazy<Version> _lazyClangVersion;
			readonly Lazy<string> _lazyClangVersionString;
			readonly Lazy<string> _lazyArchiverVersionString;
			readonly Lazy<HashSet<string>> _lazyValidAnalyzerCheckers;

			/// <summary>
			/// The --version output of each compiler and archiver path
			/// </summary>
			static readonly ConcurrentDictionary<FileReference, Lazy<string>> s_versionStrings = [];

			/// <summary>
			/// Constructor for ClangToolChainInfo
			/// </summary>
			/// <param name="basePath">The base path to the clang sdk root, if available</param>
			/// <param name="clang">The path to the compiler</param>
			/// <param name="archiver">The path to the archiver</param>
			/// <param name="logger">Logging interface</param>
			public ClangToolChainInfo(DirectoryReference? basePath, FileReference clang, FileReference archiver, ILogger logger)
			{
				Logger = logger;
				BasePath = basePath;
				Clang = clang;
				Archiver = archiver;

				_lazyClangVersion = new Lazy<Version>(() => QueryClangVersion());
				_lazyClangVersionString = new Lazy<string>(() => QueryClangVersionString());
				_lazyArchiverVersionString = new Lazy<string>(() => QueryArchiverVersionString());
				_lazyValidAnalyzerCheckers = new Lazy<HashSet<string>>(() => ClangWarnings.ValidAnalyzerCheckers(clang));
			}

			/// <summary>
			/// Lazily query the clang version. Will only be executed once.
			/// </summary>
			/// <returns>The version of clang</returns>
			/// <exception cref="BuildException"></exception>
			protected virtual Version QueryClangVersion()
			{
				Match matchClangVersion = ClangVersionRegex().Match(ClangVersionString);
				if (matchClangVersion.Success && Version.TryParse(matchClangVersion.Groups["full"].Value, out Version? clangVersion))
				{
					return clangVersion;
				}
				throw new BuildException($"Failed to query the Clang version number! Got: {ClangVersionString}");
			}

			/// <summary>
			/// Lazily query the clang version output. Will only be executed once.
			/// </summary>
			/// <returns>The standard output when running Clang --version</returns>
			protected virtual string QueryClangVersionString() => QueryVersionString(Clang);

			/// <summary>
			/// Lazily query the archiver version output. Will only be executed once.
			/// </summary>
			/// <returns>The standard output when running Archiver --version</returns>
			protected virtual string QueryArchiverVersionString() => QueryVersionString(Archiver);

			/// <summary>
			/// Runs a tool with --version once per process
			/// </summary>
			/// <param name="tool">The compiler or archiver</param>
			/// <returns>The standard output when running the tool with --version</returns>
			static string QueryVersionString(FileReference tool) => s_versionStrings.GetOrAdd(tool, toolPath => new Lazy<string>(() => Utils.RunLocalProcessAndReturnStdOut(toolPath.FullName, "--version", null))).Value;

			/// <summary>
			/// Regex to parse clang version from console output
			/// </summary>
			/// <returns></returns>
			[GeneratedRegex(@"clang version (?<full>(?<major>\d+)\.(?<minor>\d+)\.(?<patch>\d+))")]
			private static partial Regex ClangVersionRegex();
		}

		// The Clang version being used to compile
		readonly Lazy<ClangToolChainInfo> _lazyInfo;
		protected ClangToolChainInfo Info => _lazyInfo.Value;

		protected ClangToolChainOptions Options;

		protected bool OptimizeForDebugging => Options.HasFlag(ClangToolChainOptions.OptimizeForDebugging);

		/// <summary>
		/// DWARF version to generate debug info with, or null to use the compiler's default
		/// </summary>
		protected virtual int? DwarfVersion => null;

		protected bool UseDwarf64 => Options.HasFlag(ClangToolChainOptions.UseDwarf64);

		// Dummy define to work around clang compilation related to the windows maximum path length limitation
		private const string DummyStart = "-D \"DUMMY_DEFINE";
		private const string DummyEnd = "\"";
		protected static readonly string ClangDummyDefine = DummyStart + "_".PadRight(ClangCmdLineMaxSize - ClangCmdlineDangerZone - DummyStart.Length - DummyEnd.Length, 'X') + DummyEnd;
		protected const int ClangCmdLineMaxSize = 32 * 1024;
		protected const int ClangCmdlineDangerZone = 30 * 1024;

		// Target settings
		protected bool ShowIncludes = false;
		protected StaticAnalyzer StaticAnalyzer = StaticAnalyzer.None;
		protected StaticAnalyzerMode StaticAnalyzerMode = StaticAnalyzerMode.Deep;
		protected StaticAnalyzerOutputType StaticAnalyzerOutputType = StaticAnalyzerOutputType.Text;
		protected bool StaticAnalyzerClangTidyFix = false;
		protected float CompileActionWeight = 1.0f;

		public ClangToolChain(ClangToolChainOptions inOptions, ILogger inLogger)
			: base(inLogger)
		{
			Options = inOptions;

			_lazyInfo = new Lazy<ClangToolChainInfo>(() => { return GetToolChainInfo(); }); // Don't change to => GetToolChainInfo().. it doesnt produce correct code
		}

		public override void GetVersionInfo(List<string> lines)
		{
			base.GetVersionInfo(lines);

			lines.Add($"Using Clang compiler {Info.ClangVersion} ({Info.Clang})");
			lines.Add($"  {Info.ClangVersionString.ReplaceLineEndings(" ")}");
			lines.Add($"Using Clang archiver ({Info.Archiver})");
			lines.Add($"  {Info.ArchiverVersionString.ReplaceLineEndings(" ")}");

			if (TargetRules?.bPGOOptimize == true)
			{
				lines.Add(Options.HasFlag(ClangToolChainOptions.SampleBasedPGO)
					? "Using Sample-Based Profile Guided Optimization (PGO)"
					: "Using Profile Guided Optimization (PGO)");
				foreach (FileReference pgoInput in TargetRules?.PGOProfileDataFiles ?? [])
				{
					lines.Add($"  {pgoInput}");
				}
			}
			else if (TargetRules?.bPGOProfile == true)
			{
				lines.Add(Options.HasFlag(ClangToolChainOptions.SampleBasedPGO)
					? "Using Sample-Based Profile Guided Instrumentation (PGI)"
					: "Using Profile Guided Instrumentation (PGI)");
			}

			if (Options.HasFlag(ClangToolChainOptions.EnableLinkTimeOptimization))
			{
				lines.Add(Options.HasFlag(ClangToolChainOptions.EnableThinLTO)
					? "Using Thin Link Time Optimization (ThinLTO). Linking may take a while."
					: "Using Full Link Time Optimization (LTO). Linking will take a long time.");
			}

			if (Options.HasFlag(ClangToolChainOptions.EnableAddressSanitizer) ||
				Options.HasFlag(ClangToolChainOptions.EnableThreadSanitizer) ||
				Options.HasFlag(ClangToolChainOptions.EnableUndefinedBehaviorSanitizer) ||
				Options.HasFlag(ClangToolChainOptions.EnableMemorySanitizer) ||
				Options.HasFlag(ClangToolChainOptions.EnableAutoRTFMSanitizer) ||
				Options.HasFlag(ClangToolChainOptions.EnableLibFuzzer))
			{
				string sanitizerInfo = "Building with:";
				string staticOrShared = Options.HasFlag(ClangToolChainOptions.EnableSharedSanitizer) ? " dynamically" : " statically";

				sanitizerInfo += Options.HasFlag(ClangToolChainOptions.EnableAddressSanitizer) ? staticOrShared + " linked AddressSanitizer" : "";
				sanitizerInfo += Options.HasFlag(ClangToolChainOptions.EnableThreadSanitizer) ? staticOrShared + " linked ThreadSanitizer" : "";
				sanitizerInfo += Options.HasFlag(ClangToolChainOptions.EnableUndefinedBehaviorSanitizer) ? staticOrShared + " linked UndefinedBehaviorSanitizer" : "";
				sanitizerInfo += Options.HasFlag(ClangToolChainOptions.EnableMemorySanitizer) ? staticOrShared + " linked MemorySanitizer" : "";
				sanitizerInfo += Options.HasFlag(ClangToolChainOptions.EnableAutoRTFMSanitizer) ? " AutoRTFMSanitizer" : "";
				sanitizerInfo += Options.HasFlag(ClangToolChainOptions.EnableLibFuzzer) ? staticOrShared + " linked LibFuzzer" : "";

				lines.Add(sanitizerInfo);
			}
		}

		/// <inheritdoc/>
		public override void SetEnvironmentVariables()
		{
			// Don't allow the INCLUDE environment variables to propagate.
			Environment.SetEnvironmentVariable("C_INCLUDE_PATH", null);
			Environment.SetEnvironmentVariable("OBJC_INCLUDE_PATH", null);
			Environment.SetEnvironmentVariable("CPLUS_INCLUDE_PATH", null);
			Environment.SetEnvironmentVariable("OBJCPLUS_INCLUDE_PATH", null);
		}

		/// <summary>
		/// Create toolchain info. Do not call this function, use "Info" to get results
		/// </summary>
		protected abstract ClangToolChainInfo GetToolChainInfo();

		public override void GetExternalDependencies(HashSet<FileItem> externalDependencies)
		{
			base.GetExternalDependencies(externalDependencies);
			externalDependencies.Add(FileItem.GetItemByFileReference(Info.Clang));
			externalDependencies.Add(FileItem.GetItemByFileReference(Info.Archiver));
		}

		/// <summary>
		/// Whether the compiler executable should be added as an explicit prerequisite of each
		/// compile action, so that changing the compiler binary forces the source to rebuild.
		/// Needed when the compiler's reported version string doesn't change across rebuilds.
		/// </summary>
		protected virtual bool TrackCompilerAsPrerequisite(CppCompileEnvironment compileEnvironment)
		{
			return compileEnvironment.UseAutoRTFMCompiler;
		}

		public override FileReference? GetCppCompilerPath()
		{
			return _lazyInfo.Value.Clang;
		}

		public override void SetUpGlobalEnvironment(ReadOnlyTargetRules target, CppCompileEnvironment globalCompileEnvironment, LinkEnvironment globalLinkEnvironment)
		{
			base.SetUpGlobalEnvironment(target, globalCompileEnvironment, globalLinkEnvironment);

			if (target.bAllowLTCG)
			{
				Options |= ClangToolChainOptions.EnableLinkTimeOptimization;
				if (target.bPreferThinLTO)
				{
					Options |= ClangToolChainOptions.EnableThinLTO;
				}
			}

			if (target.bThinLTODistributed)
			{
				Options |= ClangToolChainOptions.ThinLTODistributed;
			}

			if (_lazyInfo.Value.BasePath != null)
			{
				globalCompileEnvironment.RootPaths.AddFolderName(CppRootPathFolder.PlatformSDK, $"{target.Platform}SDK");
				globalLinkEnvironment.RootPaths.AddFolderName(CppRootPathFolder.PlatformSDK, $"{target.Platform}SDK");
				globalCompileEnvironment.RootPaths[CppRootPathFolder.PlatformSDK] = _lazyInfo.Value.BasePath;
				globalLinkEnvironment.RootPaths[CppRootPathFolder.PlatformSDK] = _lazyInfo.Value.BasePath;

				string sdkVersion = UEBuildPlatformSDK.GetSDKForPlatform(target.Platform.ToString())?.GetInstalledVersion() ?? "0";
				string pathHash = $"{target.Platform}-{sdkVersion}-{_lazyInfo.Value.ClangVersion}";
				FileReference versionFile = FileReference.Combine(_lazyInfo.Value.BasePath, "..", "Version.txt"); // Optional AutoSDK version, may not exist
				if (FileReference.Exists(versionFile))
				{
					string contents = FileReference.ReadAllText(versionFile).ReplaceLineEndings("-").Trim();
					pathHash = $"{pathHash}-{contents}";
				}
				if (_lazyInfo.Value.CompilerBuildId != null)
				{
					pathHash = $"{pathHash}-{_lazyInfo.Value.CompilerBuildId}";
				}
				EpicGames.UBA.Utils.RegisterPathHash(_lazyInfo.Value.BasePath, pathHash);
			}

			ShowIncludes = target.bShowIncludes;
			StaticAnalyzer = target.StaticAnalyzer;
			StaticAnalyzerMode = target.StaticAnalyzerMode;
			StaticAnalyzerClangTidyFix = target.StaticAnalyzerClangTidyFix;
			StaticAnalyzerOutputType = target.StaticAnalyzerOutputType;
			CompileActionWeight = target.ClangCompileActionWeight;
		}

		public override void FinalizeOutput(ReadOnlyTargetRules target, TargetMakefileBuilder makefileBuilder, DirectoryReference exeDir)
		{
			base.FinalizeOutput(target, makefileBuilder, exeDir);

			if (target.bPGOOptimize && target.PGOProfileDataFiles is { Count: > 0 } profileData)
			{
				target.PGOProfileDataFiles.ForEach(x => makefileBuilder.AddInternalDependency(FileItem.GetItemByFileReference(x)));
			}

			if (target.bPrintToolChainTimingInfo)
			{
				TargetMakefile makefile = makefileBuilder.Makefile;
				List<IExternalAction> compileActions = [.. makefile.Actions.Where(x => x.ActionType == ActionType.Compile && x.ProducedItems.Any(i => i.HasExtension(".json")))];
				List<FileItem> timingJsonFiles = [.. compileActions.SelectMany(a => a.ProducedItems.Where(i => i.HasExtension(".json")))];

				// Handing generating aggregate timing information if we compiled more than one file.
				if (timingJsonFiles.Count > 0)
				{
					// Generate the file manifest for the aggregator.
					FileReference manifestFile = FileReference.Combine(makefile.ProjectIntermediateDirectory, $"{target.Name}TimingManifest.csv");
					if (!DirectoryReference.Exists(manifestFile.Directory))
					{
						DirectoryReference.CreateDirectory(manifestFile.Directory);
					}
					File.WriteAllLines(manifestFile.FullName, timingJsonFiles.Select(f => f.FullName[..^".json".Length]));

					FileItem aggregateOutputFile = FileItem.GetItemByFileReference(FileReference.Combine(makefile.ProjectIntermediateDirectory, $"{target.Name}.trace.csv"));
					FileItem headersOutputFile = FileItem.GetItemByFileReference(FileReference.Combine(makefile.ProjectIntermediateDirectory, $"{target.Name}.headers.csv"));
					List<string> aggregateActionArgs =
					[
						$"-ManifestFile={manifestFile.FullName}",
						$"-AggregateFile={aggregateOutputFile.FullName}",
						$"-HeadersFile={headersOutputFile.FullName}",
					];

					Action aggregateTimingInfoAction = makefileBuilder.CreateRecursiveAction<AggregateClangTimingInfo>(ActionType.ParseTimingInfo, String.Join(" ", aggregateActionArgs));
					aggregateTimingInfoAction.StatusDescription = $"Aggregating {timingJsonFiles.Count} Timing File(s)";
					aggregateTimingInfoAction.PrerequisiteItems.UnionWith(timingJsonFiles);

					aggregateTimingInfoAction.ProducedItems.Add(aggregateOutputFile);
					aggregateTimingInfoAction.ProducedItems.Add(headersOutputFile);
					makefile.OutputItems.AddRange(aggregateTimingInfoAction.ProducedItems);

					FileItem archiveOutputFile = FileItem.GetItemByFileReference(FileReference.Combine(makefile.ProjectIntermediateDirectory, $"{target.Name}.traces.zip"));
					List<string> archiveActionArgs =
					[
						$"-ManifestFile={manifestFile.FullName}",
						$"-ArchiveFile={archiveOutputFile.FullName}",
					];

					Action archiveTimingInfoAction = makefileBuilder.CreateRecursiveAction<AggregateClangTimingInfo>(ActionType.ParseTimingInfo, String.Join(" ", archiveActionArgs));
					archiveTimingInfoAction.StatusDescription = $"Archiving {timingJsonFiles.Count} Timing File(s)";
					archiveTimingInfoAction.PrerequisiteItems.UnionWith(timingJsonFiles);

					archiveTimingInfoAction.ProducedItems.Add(archiveOutputFile);
					makefile.OutputItems.AddRange(archiveTimingInfoAction.ProducedItems);

					// Extract CompileScore data from traces
					FileReference scoreDataExtractor = FileReference.Combine(Unreal.RootDirectory, "Engine", "Extras", "ThirdPartyNotUE", "CompileScore", "ScoreDataExtractor.exe");
					if (OperatingSystem.IsWindows() && FileReference.Exists(scoreDataExtractor))
					{
						FileItem compileScoreOutput = FileItem.GetItemByFileReference(FileReference.Combine(makefile.ProjectIntermediateDirectory, $"{target.Name}.scor"));

						Action compileScoreExtractorAction = makefileBuilder.CreateAction(ActionType.ParseTimingInfo);
						compileScoreExtractorAction.WorkingDirectory = Unreal.EngineSourceDirectory;
						compileScoreExtractorAction.StatusDescription = $"Extracting CompileScore";
						compileScoreExtractorAction.CanExecuteRemotely = false;
						compileScoreExtractorAction.CanExecuteRemotelyWithSNDBS = false;
						compileScoreExtractorAction.CanExecuteInUBA = false; // TODO: Unknown if supported
						compileScoreExtractorAction.PrerequisiteItems.UnionWith(timingJsonFiles);
						compileScoreExtractorAction.CommandPath = scoreDataExtractor;
						compileScoreExtractorAction.CommandArguments = $"-clang -verbosity 0 -timelinepack 1000000 -extract -i \"{NormalizeCommandLinePath(makefile.ProjectIntermediateDirectory)}\" -o \"{NormalizeCommandLinePath(compileScoreOutput)}\"";

						compileScoreExtractorAction.ProducedItems.Add(compileScoreOutput);
						compileScoreExtractorAction.ProducedItems.Add(FileItem.GetItemByFileReference(FileReference.Combine(makefile.ProjectIntermediateDirectory, $"{target.Name}.scor.gbl")));
						compileScoreExtractorAction.ProducedItems.Add(FileItem.GetItemByFileReference(FileReference.Combine(makefile.ProjectIntermediateDirectory, $"{target.Name}.scor.incl")));
						compileScoreExtractorAction.ProducedItems.Add(FileItem.GetItemByFileReference(FileReference.Combine(makefile.ProjectIntermediateDirectory, $"{target.Name}.scor.t0000")));
						makefile.OutputItems.AddRange(compileScoreExtractorAction.ProducedItems);
					}
				}
			}
		}

		/// <summary>
		/// Sanitizes a preprocessor definition argument if needed.
		/// </summary>
		/// <param name="definition">A string in the format "foo=bar" or "foo".</param>
		/// <returns>An escaped string</returns>
		protected virtual string EscapePreprocessorDefinition(string definition)
		{
			// By default don't modify preprocessor definition, handle in platform overrides.
			return definition;
		}

		/// <summary>
		/// Checks if compiler version matches the requirements
		/// </summary>
		protected bool CompilerVersionGreaterOrEqual(int major, int minor, int patch) => Info.ClangVersion >= new Version(major, minor, patch);

		/// <summary>
		/// Checks if compiler version matches the requirements
		/// </summary>
		protected bool CompilerVersionLessThan(int major, int minor, int patch) => Info.ClangVersion < new Version(major, minor, patch);

		/// <summary>
		/// Whether the linker supports the upstream distributed ThinLTO interface (--thinlto-distributor), added in LLVM 22.
		/// Platforms whose toolchain versioning diverges from upstream should override.
		/// </summary>
		protected virtual bool SupportsThinLTODistributor => CompilerVersionGreaterOrEqual(22, 0, 0);

		protected static bool IsPreprocessing(CppCompileEnvironment compileEnvironment) =>
				compileEnvironment.PrecompiledHeaderAction != PrecompiledHeaderAction.Create
			&& compileEnvironment.PreprocessOnly;

		protected bool IsAnalyzing(CppCompileEnvironment compileEnvironment) =>
				StaticAnalyzer == StaticAnalyzer.Default
			&& compileEnvironment.PrecompiledHeaderAction != PrecompiledHeaderAction.Create
			&& !compileEnvironment.DisableStaticAnalysis;

		protected bool ShouldSkipCompile(CppCompileEnvironment compileEnvironment) =>
				StaticAnalyzer is StaticAnalyzer.Default or StaticAnalyzer.ClangTidy
			&& compileEnvironment.PrecompiledHeaderAction != PrecompiledHeaderAction.Create
			&& compileEnvironment.DisableStaticAnalysis;

		protected virtual void GetCppStandardCompileArgument(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			// https://clang.llvm.org/cxx_status.html
			switch (compileEnvironment.CppStandard)
			{
				case CppStandardVersion.Cpp20:
					arguments.Add("-std=c++20");
					break;
				case CppStandardVersion.Cpp23:
					arguments.Add("-std=c++23");
					break;
				case CppStandardVersion.Cpp26:
				case CppStandardVersion.Latest:
					arguments.Add("-std=c++2c");
					break;
				default:
					throw new BuildException($"Unsupported C++ standard type set: {compileEnvironment.CppStandard}");
			}

			if (compileEnvironment.EnableCoroutines)
			{
				if (!compileEnvironment.EnableExceptions)
				{
					arguments.Add("-Wno-coroutine-missing-unhandled-exception");
				}
			}

			if (compileEnvironment.PrecompiledHeaderAction != PrecompiledHeaderAction.None)
			{
				// Validate PCH inputs by content if mtime check fails
				arguments.Add("-Xclang -fno-pch-timestamp"); // This is needed to prevent check on timestamp stored inside pch
				arguments.Add("-fpch-validate-input-files-content");
			}

			if (compileEnvironment.EnableAutoRTFMInstrumentation)
			{
				arguments.Add("-fautortfm");

				if (compileEnvironment.EnableAutoRTFMVerification)
				{
					arguments.Add("-fautortfm-verify");
				}
			}

			if (compileEnvironment.AutoRTFMVerify)
			{
				arguments.Add("-Xclang -mllvm -Xclang -autortfm-verify");
			}

			if (compileEnvironment.AutoRTFMClosedStaticLinkage)
			{
				arguments.Add("-Xclang -mllvm -Xclang -autortfm-closed-static-linkage");
			}

			if (compileEnvironment.AutoRTFMCoverage)
			{
				arguments.Add("-Xclang -mllvm -Xclang -autortfm-coverage");
			}

			if (compileEnvironment.AutoRTFMEarlyInstrumentation)
			{
				arguments.Add("-Xclang -mllvm -Xclang -autortfm-early-instrumentation");
			}

			if (compileEnvironment.AutoRTFMRedirectionInstrumentation)
			{
				arguments.Add("-Xclang -mllvm -Xclang -autortfm-enable-redirection-instrumentation");
			}
		}

		protected virtual void GetCStandardCompileArgument(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			switch (compileEnvironment.CStandard)
			{
				case CStandardVersion.None:
					break;
				case CStandardVersion.C89:
					arguments.Add("-std=c89");
					break;
				case CStandardVersion.C99:
					arguments.Add("-std=c99");
					break;
				case CStandardVersion.C11:
					arguments.Add("-std=c11");
					break;
				case CStandardVersion.C17:
					arguments.Add("-std=c17");
					break;
				case CStandardVersion.Latest:
					arguments.Add("-std=c2x");
					break;
				default:
					throw new BuildException($"Unsupported C standard type set: {compileEnvironment.CStandard}");
			}

			if (compileEnvironment.EnableAutoRTFMInstrumentation)
			{
				arguments.Add("-fautortfm");

				if (compileEnvironment.EnableAutoRTFMVerification)
				{
					arguments.Add("-fautortfm-verify");
				}
			}
		}

		protected virtual void GetCompileArguments_H(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			GetCompileArguments_CPP(compileEnvironment, arguments);
			ClangWarnings.GetHeaderDisabledWarnings(arguments);
		}

		protected virtual void GetCompileArguments_CPP(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			arguments.Add("-x c++");
			GetCppStandardCompileArgument(compileEnvironment, arguments);
		}

		protected virtual void GetCompileArguments_C(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			arguments.Add("-x c");
			GetCStandardCompileArgument(compileEnvironment, arguments);
		}

		protected virtual void GetCompileArguments_MM(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			arguments.Add("-x objective-c++");
			GetCppStandardCompileArgument(compileEnvironment, arguments);
		}

		protected virtual void GetCompileArguments_M(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			arguments.Add("-x objective-c");
			GetCStandardCompileArgument(compileEnvironment, arguments);
		}

		protected virtual void GetCompileArguments_PCH(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			arguments.Add("-x c++-header");
			arguments.Add("-fpch-instantiate-templates");
			GetCppStandardCompileArgument(compileEnvironment, arguments);
		}

		// Conditionally enable (default disabled) generation of information about every class with virtual functions for use by the C++ runtime type identification features
		// (`dynamic_cast' and `typeid'). If you don't use those parts of the language, you can save some space by using -fno-rtti.
		// Note that exception handling uses the same information, but it will generate it as needed.
		protected virtual string GetRTTIFlag(CppCompileEnvironment compileEnvironment)
		{
			return compileEnvironment.UseRTTI ? "-frtti" : "-fno-rtti";
		}

		protected virtual string GetUserIncludePathArgument(DirectoryReference includePath, CppCompileEnvironment compileEnvironment)
		{
			return $"-I\"{NormalizeCommandLinePath(includePath, compileEnvironment.RootPaths)}\"";
		}

		protected virtual string GetSystemIncludePathArgument(DirectoryReference includePath, CppCompileEnvironment compileEnvironment)
		{
			return $"-isystem\"{NormalizeCommandLinePath(includePath, compileEnvironment.RootPaths)}\"";
		}

		protected virtual DirectoryReference GetResourceDir(CppCompileEnvironment compileEnvironment)
		{
			return DirectoryReference.Combine(Info.BasePath!, "lib", "clang", Info.ClangVersion.Major.ToString());
		}

		protected virtual void GetCompileArguments_IncludePaths(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
            arguments.AddRange(compileEnvironment.UserIncludePaths.Select(includePath => GetUserIncludePathArgument(includePath, compileEnvironment)));
			arguments.AddRange(compileEnvironment.SystemIncludePaths.Select(includePath => GetSystemIncludePathArgument(includePath, compileEnvironment)));

			if (ShowIncludes)
			{
				arguments.Add("-H");
			}
		}

		protected virtual string GetPreprocessorDefinitionArgument(string definition)
		{
			return $"-D\"{EscapePreprocessorDefinition(definition)}\"";
		}

		protected virtual void GetCompileArguments_PreprocessorDefinitions(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			arguments.AddRange(compileEnvironment.Definitions.Select(definition => GetPreprocessorDefinitionArgument(definition)));

			if (compileEnvironment.PrecompiledHeaderAction == PrecompiledHeaderAction.Create && StaticAnalyzer is StaticAnalyzer.Default or StaticAnalyzer.ClangTidy)
			{
				arguments.Add(GetPreprocessorDefinitionArgument("__clang_analyzer__"));
			}
		}

		protected virtual string GetForceIncludeFileArgument(FileReference forceIncludeFile, CppCompileEnvironment compileEnvironment)
		{
			return $"-include \"{NormalizeCommandLinePath(forceIncludeFile, compileEnvironment.RootPaths)}\"";
		}

		protected virtual string GetForceIncludeFileArgument(FileItem forceIncludeFile, CppCompileEnvironment compileEnvironment)
		{
			return GetForceIncludeFileArgument(forceIncludeFile.Location, compileEnvironment);
		}

		protected virtual string GetIncludePCHFileArgument(FileReference includePCHFile, CppCompileEnvironment compileEnvironment)
		{
			return $"-include-pch \"{NormalizeCommandLinePath(includePCHFile, compileEnvironment.RootPaths)}\"";
		}

		protected virtual string GetIncludePCHFileArgument(FileItem includePCHFile, CppCompileEnvironment compileEnvironment)
		{
			return GetIncludePCHFileArgument(includePCHFile.Location, compileEnvironment);
		}

		protected virtual void GetCompileArguments_ForceInclude(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			// Add the precompiled header file's path to the force include path
			// This needs to be before the other force include paths to ensure clang uses it instead of the source header file.
			if (compileEnvironment.PrecompiledHeaderAction == PrecompiledHeaderAction.Include)
			{
				arguments.Add(GetIncludePCHFileArgument(compileEnvironment.PrecompiledHeaderFile!, compileEnvironment));
			}
			else if (compileEnvironment.PrecompiledHeaderAction == PrecompiledHeaderAction.Create && compileEnvironment.ParentPCHInstance != null)
			{
				arguments.Add(GetIncludePCHFileArgument(compileEnvironment.ParentPrecompiledHeaderFile!, compileEnvironment));
			}

			arguments.AddRange(compileEnvironment.ForceIncludeFiles.Select(forceIncludeFile => GetForceIncludeFileArgument(forceIncludeFile, compileEnvironment)));
		}

		protected virtual string GetSourceFileArgument(FileItem sourceFile, CppCompileEnvironment compileEnvironment)
		{
			return $"\"{NormalizeCommandLinePath(sourceFile, compileEnvironment.RootPaths)}\"";
		}

		protected virtual string GetOutputFileArgument(FileItem outputFile, CppRootPaths rootPaths)
		{
			return $"-o \"{NormalizeCommandLinePath(outputFile, rootPaths)}\"";
		}

        protected virtual string GetOutputFileArgument(FileItem outputFile, CppCompileEnvironment compileEnvironment)
        {
            return GetOutputFileArgument(outputFile, compileEnvironment.RootPaths);
        }

        protected virtual string GetDepencenciesListFileArgument(FileItem dependencyListFile, CppCompileEnvironment compileEnvironment)
		{
			if (IsTidying(compileEnvironment))
			{
				// clang-tidy strips every argument starting with -M before running the driver, which still translates -Wp,-MD
				return $"\"-Wp,-MD,{NormalizeCommandLinePath(dependencyListFile, compileEnvironment.RootPaths)}\"";
			}
			return $"-MD -MF\"{NormalizeCommandLinePath(dependencyListFile, compileEnvironment.RootPaths)}\"";
		}

		protected virtual string GetPreprocessDepencenciesListFileArgument(FileItem dependencyListFile, CppCompileEnvironment compileEnvironment)
		{
			return $"-M -MF\"{NormalizeCommandLinePath(dependencyListFile, compileEnvironment.RootPaths)}\"";
		}

		protected virtual string GetResponseFileArgument(FileItem responseFile, CppRootPaths rootPaths)
		{
			return $"@\"{NormalizeCommandLinePath(responseFile, rootPaths)}\"";
		}

		/// <summary>
		/// Common compile arguments that control which warnings are enabled.
		/// https://clang.llvm.org/docs/DiagnosticsReference.html
		/// </summary>
		/// <param name="compileEnvironment"></param>
		/// <param name="arguments"></param>
		protected virtual void GetCompileArguments_WarningsAndErrors(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			arguments.Add("-Wall");                                     // https://clang.llvm.org/docs/DiagnosticsReference.html#wall
			arguments.Add("-Werror");                                   // https://clang.llvm.org/docs/UsersManual.html#cmdoption-werror
			arguments.Add("-ftabstop=4");                               // Clang defaults to -ftabstop=8 which can cause misleading indentation warnings if tabs and spaces are mixed

			VersionNumber clangVersionNumber = new(Info.ClangVersion.Major, Info.ClangVersion.Minor, Info.ClangVersion.Build);
			ClangWarnings.GetWarnings(compileEnvironment, clangVersionNumber, arguments, Info.CompilerBuildId != null);

			// always use absolute paths for errors, this can help IDEs go to the error properly
			arguments.Add("-fdiagnostics-absolute-paths");  // https://clang.llvm.org/docs/ClangCommandLineReference.html#cmdoption-clang-fdiagnostics-absolute-paths

			// https://clang.llvm.org/docs/ClangCommandLineReference.html#cmdoption-cla-fcolor-diagnostics
			if (Log.ColorConsoleOutput)
			{
				arguments.Add("-fdiagnostics-color");
			}

			// https://clang.llvm.org/docs/ClangCommandLineReference.html#cmdoption-clang-fdiagnostics-format
			if (OperatingSystem.IsWindows())
			{
				arguments.Add("-fdiagnostics-format=msvc");
			}

			// Set the output directory for crashes
			// https://clang.llvm.org/docs/ClangCommandLineReference.html#cmdoption-clang-fcrash-diagnostics-dir
			DirectoryReference? crashDiagnosticDirectory = DirectoryReference.FromString(compileEnvironment.CrashDiagnosticDirectory);
			if (crashDiagnosticDirectory != null)
			{
				if (DirectoryReference.Exists(crashDiagnosticDirectory))
				{
					arguments.Add($"-fcrash-diagnostics-dir=\"{NormalizeCommandLinePath(crashDiagnosticDirectory, compileEnvironment.RootPaths)}\"");
				}
				else
				{
					Log.TraceWarningOnce("CrashDiagnosticDirectory has been specified but directory \"{CrashDiagnosticDirectory}\" does not exist. Compiler argument \"-fcrash-diagnostics-dir\" has been discarded.", crashDiagnosticDirectory);
				}
			}
		}

		/// <summary>
		/// Compile arguments for FP semantics
		/// </summary>
		/// <param name="compileEnvironment"></param>
		/// <param name="arguments"></param>
		protected virtual void GetCompileArguments_FPSemantics(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			switch (compileEnvironment.FPSemantics)
			{
				case FPSemanticsMode.Default: // Default to precise FP semantics.
				case FPSemanticsMode.Precise:
					// Clang defaults to -ffp-contract=on, which allows fusing multiplications and additions into FMAs.
					arguments.Add("-ffp-contract=off");
					break;
				case FPSemanticsMode.Imprecise:
					arguments.Add("-ffast-math");
					arguments.Add("-fhonor-infinities");
					if (Info.ClangVersion.Major >= 19)
					{
						arguments.Add("-fhonor-nans");
					}
					arguments.Add("-fno-reciprocal-math");
					break;
				default:
					throw new BuildException($"Unsupported FP semantics: {compileEnvironment.FPSemantics}");
			}
		}

		/// <summary>
		/// Compile arguments for optimization settings, such as profile guided optimization and link time optimization
		/// </summary>
		/// <param name="compileEnvironment"></param>
		/// <param name="arguments"></param>
		protected virtual void GetCompileArguments_Optimizations(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			bool ltoEnabled = Options.HasFlag(ClangToolChainOptions.EnableLinkTimeOptimization);
			bool spgoEnabled = Options.HasFlag(ClangToolChainOptions.SampleBasedPGO);

			// Link Time Optimization (LTO)
			if (ltoEnabled)
			{
				arguments.Add(Options.HasFlag(ClangToolChainOptions.EnableThinLTO) ? "-flto=thin" : "-flto");

				if (compileEnvironment.DevirtualizeFunctionCalls)
				{
					arguments.Add("-fwhole-program-vtables");
					arguments.Add("-fforce-emit-vtables");
					// do not add -fstrict-vtable-pointers here as it is known to cause various issues
				}
			}

			// Profile Guided Optimization (PGO)
			if (compileEnvironment.PGOOptimize)
			{
				if (spgoEnabled)
				{
					arguments.Add($"-fprofile-sample-use=\"{NormalizeCommandLinePath(compileEnvironment.PGOProfileFile, compileEnvironment.RootPaths)}\"");
				}
				else
				{
					arguments.Add($"-fprofile-use=\"{NormalizeCommandLinePath(compileEnvironment.PGOProfileFile, compileEnvironment.RootPaths)}\"");
				}
			}
			else if (compileEnvironment.PGOProfile)
			{
				if (spgoEnabled)
				{
					arguments.Add("-gdwarf");
					arguments.Add("-gsplit-dwarf");
					arguments.Add("-gline-tables-only");
					arguments.Add("-fdebug-info-for-profiling");
					arguments.Add("-funique-internal-linkage-names");
				}
				else
				{
					arguments.Add("-fprofile-generate");
				}
			}

			if (!compileEnvironment.UseInlining)
			{
				arguments.Add("-fno-inline-functions");
			}

			// We have 'this' vs nullptr comparisons that get optimized away for newer versions of Clang, which is undesirable until we refactor these checks.
			arguments.Add("-fno-delete-null-pointer-checks");

			// Clang 23 marks the 'this' of a destructor as dead_on_return, which removes stores a destructor makes to its own object.
			// We have statics that are used after they are destroyed at exit and rely on those stores (SOL-10581).
			if (CompilerVersionGreaterOrEqual(23, 0, 0))
			{
				arguments.Add("-fno-lifetime-dse");
			}
		}

		/// <summary>
		/// Compile arguments for architecture specific settings
		/// </summary>
		/// <param name="compileEnvironment"></param>
		/// <param name="arguments"></param>
		protected virtual void GetCompileArguments_Architecture(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			if (compileEnvironment.Architecture.bIsX64)
			{
				// UE minspec is 4.2
				arguments.Add("-msse4.2");
			}

			// architecture (all but None are AVX)
			if (compileEnvironment.Architecture == UnrealArch.X64 && compileEnvironment.MinCpuArchX64 != MinimumCpuArchitectureX64.None)
			{
				// The binary created will be targeting AVX instructions. Machines without AVX support will crash on any AVX instructions if they run this compilation unit.
				MinimumCpuArchitectureX64 minCpuArchX64 = compileEnvironment.MinCpuArchX64;
				VersionNumber clangVersion = new(Info.ClangVersion.Major, Info.ClangVersion.Minor, Info.ClangVersion.Build);
				// Downgrade AVX if unsupported by Clang version
				if (clangVersion < new VersionNumber(20, 1) && minCpuArchX64 >= MinimumCpuArchitectureX64.AVX10_2)
				{
					minCpuArchX64 = MinimumCpuArchitectureX64.AVX10_1;
				}
				if (clangVersion < new VersionNumber(18, 1) && minCpuArchX64 >= MinimumCpuArchitectureX64.AVX10_1)
				{
					minCpuArchX64 = MinimumCpuArchitectureX64.AVX512;
				}

				// AVX available implies sse4 and sse2 available.
				// Inform Unreal code that we have sse2, sse4, and AVX, both available to compile and available to run
				// By setting the ALWAYS_HAS defines, we we direct Unreal code to skip cpuid checks to verify that the running hardware supports sse/avx.
				arguments.Add("-DPLATFORM_ENABLE_VECTORINTRINSICS=1");

				if (minCpuArchX64 >= MinimumCpuArchitectureX64.AVX)
				{
					// Apparently MSVC enables (a subset?) of BMI (bit manipulation instructions) when /arch:AVX is set. Some code relies on this, so mirror it by enabling BMI1
					arguments.Add("-mavx");
					arguments.Add("-mbmi");
					// Inform Unreal code that we have sse2, sse4, and AVX, both available to compile and available to run
					arguments.Add("-DPLATFORM_MAYBE_HAS_AVX=1");
					// By setting the ALWAYS_HAS defines, we we direct Unreal code to skip cpuid checks to verify that the running hardware supports sse/avx.
					arguments.Add("-DPLATFORM_ALWAYS_HAS_AVX=1");
				}

				if (minCpuArchX64 >= MinimumCpuArchitectureX64.AVX2)
				{
					arguments.Add("-mavx2");
					arguments.Add("-mfma"); // Matching MSVC which includes FMA with /arch:AVX2
					arguments.Add("-DPLATFORM_ALWAYS_HAS_AVX_2=1");
				}

				if (minCpuArchX64 >= MinimumCpuArchitectureX64.AVX512)
				{
					// Match MSVC which says (https://learn.microsoft.com/en-us/cpp/build/reference/arch-x64?view=msvc-170):
					// > The __AVX512F__, __AVX512CD__, __AVX512BW__, __AVX512DQ__ and __AVX512VL__ preprocessor symbols are defined when the /arch:AVX512 compiler option is specified
					if (minCpuArchX64 < MinimumCpuArchitectureX64.AVX10_1)
					{
						arguments.Add("-mavx512f");
						arguments.Add("-mavx512cd");
						arguments.Add("-mavx512bw");
						arguments.Add("-mavx512dq");
						arguments.Add("-mavx512vl");
					}

					arguments.Add("-DPLATFORM_ALWAYS_HAS_AVX_512=1");
				}

				if (minCpuArchX64 >= MinimumCpuArchitectureX64.AVX10_1)
				{
					arguments.Add("-DPLATFORM_ALWAYS_HAS_AVX_10_1=1");
					arguments.Add("-mavx10.1");
				}

				if (minCpuArchX64 >= MinimumCpuArchitectureX64.AVX10_2)
				{
					arguments.Add("-DPLATFORM_ALWAYS_HAS_AVX_10_2=1");
					arguments.Add("-mavx10.2");
				}
			}

			// Compile with support for APX on X64 architectures
			if (compileEnvironment.Architecture == UnrealArch.X64 && compileEnvironment.MinCpuArchAPX)
			{
				arguments.Add("-mapxf");
			}

			// Treat chars as signed on arm64
			if (compileEnvironment.Architecture == UnrealArch.Arm64)
			{
				arguments.Add("-fsigned-char");

				// For the Graviton targets, desired optional features are enabled by default,
				// with the exception of crypto, which may be disabled by default due to export
				// restrictions.
				switch (compileEnvironment.MinArm64CpuTarget)
				{
					case Arm64TargetCpuType.Graviton2:
						arguments.Add("-march=armv8.2-a+fp16+rcpc+dotprod+crypto");
						arguments.Add("-mtune=neoverse-n1");
						break;

					case Arm64TargetCpuType.GravitonSVE:
						arguments.Add("-mcpu=neoverse-512tvb+crypto");
						break;

					case Arm64TargetCpuType.Graviton3:
						arguments.Add("-mcpu=neoverse-512tvb+bf16+rng+crypto");
						arguments.Add("-mtune=neoverse-v1");
						break;

					case Arm64TargetCpuType.Graviton4:
						arguments.Add("-mcpu=neoverse-v2+crypto");
						break;
				}
			}
		}

		/// <summary>
		/// Compile arguments for debug settings
		/// </summary>
		/// <param name="compileEnvironment"></param>
		/// <param name="arguments"></param>
		protected virtual void GetCompileArguments_Debugging(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			// Optionally enable exception handling (off by default since it generates extra code needed to propagate exceptions)
			if (compileEnvironment.EnableExceptions)
			{
				arguments.Add("-fexceptions");
				arguments.Add("-DPLATFORM_EXCEPTIONS_DISABLED=0");
			}
			else
			{
				arguments.Add("-fno-exceptions");
				arguments.Add("-DPLATFORM_EXCEPTIONS_DISABLED=1");
			}

			if (OptimizeForDebugging)
			{
				arguments.Add("-fextend-lifetimes");
			}

			if (compileEnvironment.CreateDebugInfo)
			{
				if (DwarfVersion != null)
				{
					arguments.Add($"-gdwarf-{DwarfVersion}");
				}

				if (UseDwarf64)
				{
					arguments.Add("-gdwarf64");
				}

				if (Options.HasFlag(ClangToolChainOptions.CompressDebugFile))
				{
					arguments.Add("-gz=zlib");
				}

				if (compileEnvironment.DebugNoInlineLineTables)
				{
					arguments.Add("-gno-inline-line-tables");
				}

				if (compileEnvironment.DebugSimpleTemplateNames)
				{
					arguments.Add("-gsimple-template-names");
				}

				if (Options.HasFlag(ClangToolChainOptions.TuneDebugInfoForLLDB))
				{
					arguments.Add("-glldb");
				}

				// Must come after the other -g options, clang takes the debug info kind from the last one
				arguments.Add(compileEnvironment.DebugLineTablesOnly ? "-gline-tables-only" : "-g");
			}
		}

		/// <summary>
		/// Compile arguments for sanitizers
		/// </summary>
		/// <param name="compileEnvironment"></param>
		/// <param name="arguments"></param>
		protected virtual void GetCompilerArguments_Sanitizers(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			// ASan
			if (Options.HasFlag(ClangToolChainOptions.EnableAddressSanitizer))
			{
				arguments.Add("-fsanitize=address");
				arguments.Add("-fsanitize-recover=address");
			}

			// TSan
			if (Options.HasFlag(ClangToolChainOptions.EnableThreadSanitizer))
			{
				arguments.Add("-fsanitize=thread");
			}

			// UBSan
			if (Options.HasFlag(ClangToolChainOptions.EnableUndefinedBehaviorSanitizer))
			{
				arguments.Add("-fsanitize=undefined");
			}

			// MSan
			if (Options.HasFlag(ClangToolChainOptions.EnableMemorySanitizer))
			{
				arguments.Add("-fsanitize=memory");
			}

			// AutoRTFMSan
			if (Options.HasFlag(ClangToolChainOptions.EnableAutoRTFMSanitizer) &&
				compileEnvironment.UseAutoRTFMCompiler)
			{
				arguments.Add("-fsanitize=autortfm");
			}

			// LibFuzzer
			if (Options.HasFlag(ClangToolChainOptions.EnableLibFuzzer))
			{
				arguments.Add("-fsanitize=fuzzer");
			}
		}

		/// <summary>
		/// Additional compile arguments.
		/// </summary>
		/// <param name="compileEnvironment"></param>
		/// <param name="arguments"></param>
		protected virtual void GetCompileArguments_AdditionalArgs(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			if (!String.IsNullOrWhiteSpace(compileEnvironment.AdditionalArguments))
			{
				arguments.Add(compileEnvironment.AdditionalArguments);
			}
		}

		/// <summary>
		/// Compile arguments for running clang-analyze.
		/// </summary>
		/// <param name="compileEnvironment"></param>
		/// <param name="arguments"></param>
		protected virtual void GetCompileArguments_Analyze(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			arguments.Add("-Wno-unused-command-line-argument");

			// Enable the static analyzer with default checks.
			arguments.Add("--analyze");

			// Write out a pretty web page with navigation to understand how the analysis was derived if HTML is enabled.
#pragma warning disable CA1308 // Normalize strings to uppercase - Clang arg may be case-sensitive
			arguments.Add($"-Xclang -analyzer-output={StaticAnalyzerOutputType.ToString().ToLowerInvariant()}");
#pragma warning restore CA1308

			// Needed for some of the C++ checkers.
			arguments.Add("-Xclang -analyzer-config -Xclang aggressive-binary-operation-simplification=true");

			// If writing to HTML, use the source filename as a basis for the report filename.
			arguments.Add("-Xclang -analyzer-config -Xclang stable-report-filename=true");
			arguments.Add("-Xclang -analyzer-config -Xclang report-in-main-source-file=true");
			arguments.Add("-Xclang -analyzer-config -Xclang path-diagnostics-alternate=true");

			// Run shallow analyze if requested.
			if (StaticAnalyzerMode == StaticAnalyzerMode.Shallow)
			{
				arguments.Add("-Xclang -analyzer-config -Xclang mode=shallow");
			}

			if (compileEnvironment.StaticAnalyzerCheckers.Count > 0)
			{
				// Disable all default checks
				arguments.Add("--analyzer-no-default-checks");

				// Only enable specific checkers.
				foreach (string checker in compileEnvironment.StaticAnalyzerCheckers.Where(Info.ValidAnalyzerCheckers.Contains))
				{
					arguments.Add($"-Xclang -analyzer-checker -Xclang {checker}");
				}
			}
			else
			{
				// Disable default checks.
				foreach (string checker in compileEnvironment.StaticAnalyzerDisabledCheckers.Where(Info.ValidAnalyzerCheckers.Contains))
				{
					arguments.Add($"-Xclang -analyzer-disable-checker -Xclang {checker}");
				}
				// Enable additional non-default checks.
				foreach (string checker in compileEnvironment.StaticAnalyzerAdditionalCheckers.Where(Info.ValidAnalyzerCheckers.Contains))
				{
					arguments.Add($"-Xclang -analyzer-checker -Xclang {checker}");
				}
			}
		}

		/// <summary>
		/// Common compile arguments for all files in a module.
		/// Override and call base.GetCompileArguments_Global() in derived classes.
		/// </summary>
		///
		/// <param name="compileEnvironment"></param>
		/// <param name="arguments"></param>
		protected virtual void GetCompileArguments_Global(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			// build up the commandline common to C and C++
			arguments.Add("-c");
			arguments.Add("-pipe");
			arguments.Add("-ffile-reproducible");

			// Add include paths to the argument list.
			GetCompileArguments_IncludePaths(compileEnvironment, arguments);

			// Add preprocessor definitions to the argument list.
			GetCompileArguments_PreprocessorDefinitions(compileEnvironment, arguments);

			// Add warning and error flags to the argument list.
			GetCompileArguments_WarningsAndErrors(compileEnvironment, arguments);

			// Add FP semantics flags to the argument list.
			GetCompileArguments_FPSemantics(compileEnvironment, arguments);

			// Add optimization flags to the argument list.
			GetCompileArguments_Optimizations(compileEnvironment, arguments);

			// Add architecture flags to the argument list.
			GetCompileArguments_Architecture(compileEnvironment, arguments);

			// Add debugging flags to the argument list.
			GetCompileArguments_Debugging(compileEnvironment, arguments);

			// Add sanitizer flags to the argument list.
			GetCompilerArguments_Sanitizers(compileEnvironment, arguments);

			// Add analysis flags to the argument list.
			if (IsAnalyzing(compileEnvironment))
			{
				GetCompileArguments_Analyze(compileEnvironment, arguments);
			}
			else if (IsTidying(compileEnvironment))
			{
				GetCompileArguments_Tidy(compileEnvironment, arguments);
			}
		}

		protected virtual string GetFileNameFromExtension(string absolutePath, string extension)
		{
			return Path.GetFileName(absolutePath) + extension;
		}

		/// <summary>
		/// Compile arguments for specific files in a module. Also updates Action and CPPOutput results.
		/// </summary>
		/// <param name="compileEnvironment"></param>
		/// <param name="sourceFile"></param>
		/// <param name="outputDir"></param>
		/// <param name="arguments"></param>
		/// <param name="compileAction"></param>
		/// <param name="compileResult"></param>
		/// <returns>Path to the target file (such as .o)</returns>
		protected virtual FileItem GetCompileArguments_FileType(CppCompileEnvironment compileEnvironment, FileItem sourceFile, DirectoryReference outputDir, List<string> arguments, Action compileAction, CPPOutput compileResult)
		{
			// Add the additional response files
			foreach (FileItem additionalResponseFile in compileEnvironment.AdditionalResponseFiles)
			{
				arguments.Add(GetResponseFileArgument(additionalResponseFile, compileEnvironment.RootPaths));
			}

			// Add force include paths to the argument list.
			GetCompileArguments_ForceInclude(compileEnvironment, arguments);

			// Add the C++ source file and its included files to the prerequisite item list.
			compileAction.PrerequisiteItems.UnionWith(compileEnvironment.ForceIncludeFiles);
			compileAction.PrerequisiteItems.UnionWith(compileEnvironment.AdditionalPrerequisites);
			compileAction.PrerequisiteItems.Add(sourceFile);

			if (compileEnvironment.FileInlineSourceMap.TryGetValue(sourceFile, out HashSet<FileItem>? inlinedFiles))
			{
				compileAction.PrerequisiteItems.UnionWith(inlinedFiles);
			}

			string extension = Path.GetExtension(sourceFile.AbsolutePath).ToUpperInvariant();
			if (compileEnvironment.PrecompiledHeaderAction == PrecompiledHeaderAction.Create)
			{
				GetCompileArguments_PCH(compileEnvironment, arguments);
			}
			else if (extension == ".C")
			{
				// Compile the file as C code.
				GetCompileArguments_C(compileEnvironment, arguments);
			}
			else if (extension == ".MM")
			{
				// Compile the file as Objective-C++ code.
				GetCompileArguments_MM(compileEnvironment, arguments);
			}
			else if (extension == ".M")
			{
				// Compile the file as Objective-C code.
				GetCompileArguments_M(compileEnvironment, arguments);
			}
			else if (extension == ".H")
			{
				// Compile the file as C++ code with some additional arguments
				GetCompileArguments_H(compileEnvironment, arguments);
			}
			else
			{
				// Compile the file as C++ code.
				GetCompileArguments_CPP(compileEnvironment, arguments);
			}

			if (compileEnvironment.PrecompiledHeaderAction == PrecompiledHeaderAction.Include)
			{
				compileAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(compileEnvironment.PrecompiledHeaderIncludeFilename!));

				PrecompiledHeaderInstance? pchInstance = compileEnvironment.PCHInstance;
				while (pchInstance != null)
				{
					compileAction.PrerequisiteItems.Add(pchInstance.Output.GetPrecompiledHeaderFile(compileEnvironment.Architecture)!);
					compileAction.PrerequisiteItems.Add(pchInstance.HeaderFile!);
					pchInstance = pchInstance.ParentPCHInstance;
				}
			}

			string fileName = sourceFile.Name;

			FileItem outputFile;
			if (compileEnvironment.PrecompiledHeaderAction == PrecompiledHeaderAction.Create)
			{
				outputFile = FileItem.GetItemByFileReference(FileReference.Combine(outputDir, GetFileNameFromExtension(fileName, ".gch")));
				compileResult.PrecompiledHeaderFile = outputFile;

				PrecompiledHeaderInstance? parentPCHInstance = compileEnvironment.ParentPCHInstance;
				while (parentPCHInstance != null)
				{
					compileAction.PrerequisiteItems.Add(parentPCHInstance.Output.GetPrecompiledHeaderFile(compileEnvironment.Architecture)!);
					compileAction.PrerequisiteItems.Add(parentPCHInstance.HeaderFile!);
					parentPCHInstance = parentPCHInstance.ParentPCHInstance;
				}
			}
			else if (IsPreprocessing(compileEnvironment))
			{
				outputFile = FileItem.GetItemByFileReference(FileReference.Combine(outputDir, GetFileNameFromExtension(fileName, ".i")));
				compileResult.ObjectFiles.Add(outputFile);

				// Clang does EITHER pre-process or object file.
				arguments.Add("-E"); // Only run the preprocessor
				arguments.Add("-fuse-line-directives"); // Use #line in preprocessed output
			}
			else if (IsAnalyzing(compileEnvironment) || IsTidying(compileEnvironment))
			{
				// Clang analysis does not actually create an object, use the dependency list as the response filename
				outputFile = FileItem.GetItemByFileReference(FileReference.Combine(outputDir, GetFileNameFromExtension(fileName, ".d")));
				compileResult.ObjectFiles.Add(outputFile);
			}
			else
			{
				string objectFileExtension = (compileEnvironment.AdditionalArguments?.Contains("-emit-llvm", StringComparison.Ordinal) ?? false) ? ".bc" : ".o";
				outputFile = FileItem.GetItemByFileReference(FileReference.Combine(outputDir, GetFileNameFromExtension(fileName, objectFileExtension)));
				compileResult.ObjectFiles.Add(outputFile);
			}

			// Add profdata as a prerequisite for pgo optimize
			if (compileEnvironment.PGOOptimize)
			{
				compileAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(compileEnvironment.PGOProfileFile));
			}

			// FPassPlugin
			foreach (string passPlugin in compileEnvironment.FPassPlugins)
			{
			FileReference? passPluginFile = FileReference.FromString(passPlugin);
			if (passPluginFile != null && FileReference.Exists(passPluginFile))
			{
				arguments.Add($"-fpass-plugin=\"{NormalizeCommandLinePath(passPluginFile, compileEnvironment.RootPaths)}\"");
				compileAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(passPluginFile));
			}
			}

			// Add the output file to the produced item list.
			compileAction.ProducedItems.Add(outputFile);

			// clang-tidy takes the source file ahead of the compiler arguments
			bool isTidying = IsTidying(compileEnvironment);
			if (!isTidying)
			{
				// Add the source file path to the command-line.
				arguments.Add(GetSourceFileArgument(sourceFile, compileEnvironment));
			}

			// Generate the included header dependency list
			{
				FileItem dependencyListFile = FileItem.GetItemByFileReference(FileReference.Combine(outputDir, GetFileNameFromExtension(fileName, ".d")));
				arguments.Add(GetDepencenciesListFileArgument(dependencyListFile, compileEnvironment));
				compileAction.DependencyListFile = dependencyListFile;
				compileAction.ProducedItems.Add(dependencyListFile);
			}

			if (!IsAnalyzing(compileEnvironment) && !isTidying)
			{
				// Generate the timing info
				if (compileEnvironment.PrintTimingInfo)
				{
					FileItem traceFile = FileItem.GetItemByFileReference(FileReference.Combine(outputDir, GetFileNameFromExtension(fileName, ".json")));
					arguments.Add("-ftime-trace");
					compileAction.ProducedItems.Add(traceFile);
				}

				// Add the parameters needed to compile the output file to the command-line.
				arguments.Add(GetOutputFileArgument(outputFile, compileEnvironment));
			}

			// Add additional arguments to the argument list, must be the final arguments added
			GetCompileArguments_AdditionalArgs(compileEnvironment, arguments);

			return outputFile;
		}

		protected virtual List<string> ExpandResponseFileContents(List<string> responseFileContents)
		{
			// This code is optimized for the scenario where ResponseFile has no variables to expand
			List<string> newList = responseFileContents;
			for (int i = 0; i != newList.Count; ++i)
			{
				string line = responseFileContents[i];
				string newLine = Utils.ExpandVariables(line);
				if (newLine == line)
				{
					continue;
				}

				lock (responseFileContents)
				{
					if (newList == responseFileContents)
					{
						newList = [.. responseFileContents];
					}
				}
				newList[i] = newLine;
			}
			return newList;
		}

		public override IEnumerable<string> GetGlobalCommandLineArgs(CppCompileEnvironment compileEnvironment)
		{
			List<string> arguments = [];
			GetCompileArguments_Global(new CppCompileEnvironment(compileEnvironment), arguments);
			return arguments;
		}

		public override IEnumerable<string> GetCPPCommandLineArgs(CppCompileEnvironment compileEnvironment)
		{
			List<string> arguments = [];
			GetCompileArguments_CPP(compileEnvironment, arguments);
			return arguments;
		}

		public override IEnumerable<string> GetCCommandLineArgs(CppCompileEnvironment compileEnvironment)
		{
			List<string> arguments = [];
			GetCompileArguments_C(compileEnvironment, arguments);
			return arguments;
		}

		public override CppCompileEnvironment CreateSharedResponseFile(CppCompileEnvironment compileEnvironment, FileReference outResponseFile, IActionGraphBuilder graph)
		{
			CppCompileEnvironment newCompileEnvironment = new(compileEnvironment);
			List<string> arguments = [];

			GetCompileArguments_Global(compileEnvironment, arguments);
			GetCompileArguments_AutoRTFM(compileEnvironment, arguments);

			// Stash shared include paths for validation purposes
			newCompileEnvironment.SharedUserIncludePaths = [.. newCompileEnvironment.UserIncludePaths];
			newCompileEnvironment.SharedSystemIncludePaths = [.. newCompileEnvironment.SystemIncludePaths];

			newCompileEnvironment.UserIncludePaths.Clear();
			newCompileEnvironment.SystemIncludePaths.Clear();

			arguments = ExpandResponseFileContents(arguments);

			FileItem fileItem = FileItem.GetItemByFileReference(outResponseFile);
			graph.CreateIntermediateTextFile(fileItem, arguments);

			newCompileEnvironment.AdditionalPrerequisites.Add(fileItem);
			newCompileEnvironment.AdditionalResponseFiles.Add(fileItem);
			newCompileEnvironment.HasSharedResponseFile = true;

			return newCompileEnvironment;
		}

		public override void CreateSpecificFileAction(CppCompileEnvironment compileEnvironment, DirectoryReference sourceDir, DirectoryReference outputDir, IActionGraphBuilder graph)
		{
			// This is not supported for now.. If someone wants it we can implement it
			if (compileEnvironment.Architectures.bIsMultiArch)
			{
				return;
			}

			List<string> globalArguments = [];
			if (!compileEnvironment.HasSharedResponseFile)
			{
				GetCompileArguments_Global(compileEnvironment, globalArguments);
			}

			string dummyName = "SingleFile.cpp";
			FileItem dummyFile = FileItem.GetItemByFileReference(FileReference.Combine(outputDir, dummyName));
			CPPOutput result = new();
			ClangSpecificFileActionGraphBuilder graphBuilder = new(Logger);
			Action action = CompileCPPFile(compileEnvironment, dummyFile, outputDir, "<Unknown>", graphBuilder, globalArguments, result);
			action.PrerequisiteItems.RemoveWhere(file => file.Name.Contains(dummyName, StringComparison.Ordinal));
			action.CanExecuteRemotely = !(IsTidying(compileEnvironment) && StaticAnalyzerClangTidyFix);
			action.CanExecuteRemotelyWithSNDBS = action.CanExecuteRemotely && !compileEnvironment.BuildLocallyWithSNDBS;
			action.Weight = CompileActionWeight;

			graph.AddAction(new ClangSpecificFileAction(sourceDir, NormalizeCommandLinePath(sourceDir, compileEnvironment.RootPaths), outputDir, action));
		}

		/// <summary>
		/// Adds the AutoRTFM arguments, which are the same for every file compiled with the environment. They go in the
		/// shared response file when there is one, rather than being repeated in every action's response file.
		/// </summary>
		void GetCompileArguments_AutoRTFM(CppCompileEnvironment compileEnvironment, List<string> arguments)
		{
			if (!compileEnvironment.UseAutoRTFMCompiler)
			{
				return;
			}

			foreach (FileItem file in compileEnvironment.AutoRTFMExternalMappingFiles)
			{
				arguments.Add($"-Xclang -autortfm-mappings -Xclang \"{NormalizeCommandLinePath(file.Location, compileEnvironment.RootPaths)}\"");
			}

			if (compileEnvironment.AutoRTFMModuleDefaultsFile != null)
			{
				arguments.Add($"-Xclang -autortfm-module-defaults -Xclang \"{NormalizeCommandLinePath(compileEnvironment.AutoRTFMModuleDefaultsFile.Location, compileEnvironment.RootPaths)}\"");
			}
		}

		protected virtual Action CompileCPPFile(CppCompileEnvironment compileEnvironment, FileItem sourceFile, DirectoryReference outputDir, string moduleName, IActionGraphBuilder graph, IReadOnlyCollection<string> globalArguments, CPPOutput result)
		{
			Action compileAction = graph.CreateAction(ActionType.Compile);
			compileAction.RootPaths = compileEnvironment.RootPaths;

			compileAction.Weight = CompileActionWeight;

			// copy the global arguments into the file arguments, so GetCompileArguments_FileType can remove entries if needed (special case but can be important)
			List<string> fileArguments = [.. globalArguments];

			// Track the compiler executable itself as a prerequisite of the compile action when its version string can't be relied on to change across rebuilds.
			if (TrackCompilerAsPrerequisite(compileEnvironment))
			{
				compileAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(Info.Clang));
			}

			// AutoRTFM also depends on external mapping files, which requires a full rebuild when changed.
			if (compileEnvironment.UseAutoRTFMCompiler)
			{
				foreach (FileItem file in compileEnvironment.AutoRTFMExternalMappingFiles)
				{
					compileAction.PrerequisiteItems.Add(file);
				}

				if (compileEnvironment.AutoRTFMModuleDefaultsFile != null)
				{
					compileAction.PrerequisiteItems.Add(compileEnvironment.AutoRTFMModuleDefaultsFile);
				}
			}

			// The shared response file carries the AutoRTFM arguments when there is one
			if (!compileEnvironment.HasSharedResponseFile)
			{
				GetCompileArguments_AutoRTFM(compileEnvironment, fileArguments);
			}

			// Add C or C++ specific compiler arguments and get the target file so we can get the correct output path.
			FileItem targetFile = GetCompileArguments_FileType(compileEnvironment, sourceFile, outputDir, fileArguments, compileAction, result);

			// Creates the path to the response file using the name of the output file and creates its contents.
			FileReference responseFileName = GetResponseFileName(targetFile);
			List<string> responseFileContents = ExpandResponseFileContents(fileArguments);

			if (OperatingSystem.IsWindows())
			{
				// Enables Clang Cmd Line Work Around
				// Clang reads the response file and computes the total cmd line length.
				// Depending on the length it will then use either cmd line or response file mode.
				// Clang currently underestimates the total size of the cmd line, which can trigger the following clang error in cmd line mode:
				// >>>> xxx-clang.exe': The filename or extension is too long.  (0xCE)
				// Clang processes and modifies the response file contents and this makes the final cmd line size hard for us to predict.
				// To be conservative we add a dummy define to inflate the response file size and force clang to use the response file mode when we are close to the limit.
				int cmdLineLength = Info.Clang.ToString().Length;
				foreach (string line in responseFileContents)
				{
					cmdLineLength += 1 + line.Length;
				}

				bool isInDangerZone = cmdLineLength >= ClangCmdlineDangerZone && cmdLineLength <= ClangCmdLineMaxSize;
				if (isInDangerZone)
				{
					responseFileContents.Add(ClangDummyDefine);
				}
			}

			// Adds the response file to the compiler input.
			compileAction.ResponseFileContents = [.. responseFileContents];
			FileItem compilerResponseFileItem = graph.CreateIntermediateTextFile(responseFileName, compileAction.ResponseFileContents);
			string commandArguments = GetResponseFileArgument(compilerResponseFileItem, compileEnvironment.RootPaths);

			bool isTidying = IsTidying(compileEnvironment);
			if (isTidying)
			{
				List<string> tidyArguments = [];
				GetClangTidyArguments(compileEnvironment, sourceFile, tidyArguments);
				tidyArguments.Add("--");
				tidyArguments.Add(commandArguments);
				commandArguments = String.Join(' ', tidyArguments);

				if (compileEnvironment.StaticAnalyzerClangTidyConfigFile != null)
				{
					compileAction.PrerequisiteItems.Add(FileItem.GetItemByFileReference(compileEnvironment.StaticAnalyzerClangTidyConfigFile));
				}
			}

			if (MergeModules && !isTidying && compileEnvironment.PrecompiledHeaderAction != PrecompiledHeaderAction.Create)
			{
				commandArguments += $" {MergeModulesAdditionalOptions}";
				FileItem symFile = FileItem.GetItemByFileReference(FileReference.Combine(outputDir, Path.GetFileName(sourceFile.AbsolutePath) + ".exi"));
				compileAction.ProducedItems.Add(symFile);
			}

			compileAction.CommandArguments = commandArguments;
			compileAction.PrerequisiteItems.Add(compilerResponseFileItem);

			compileAction.WorkingDirectory = Unreal.EngineSourceDirectory;
			compileAction.CommandPath = isTidying ? Info.ClangTidy : Info.Clang;
			compileAction.CommandVersion = Info.CompilerBuildId != null ? $"{Info.ClangVersionString} {Info.CompilerBuildId}" : Info.ClangVersionString;
			compileAction.UBACompressOutputs = AllowUbaCompression;
			compileAction.UBANoWriteOutputs = !UbaWriteToDisk;
			compileAction.CommandDescription = IsPreprocessing(compileEnvironment) ? "Preprocess" : IsAnalyzing(compileEnvironment) || isTidying ? "Analyze" : "Compile";
			UnrealArchitectureConfig archConfig = UnrealArchitectureConfig.ForPlatform(compileEnvironment.Platform);
			if (archConfig.Mode != UnrealArchitectureMode.SingleArchitecture)
			{
				string readableArch = archConfig.ConvertToReadableArchitecture(compileEnvironment.Architecture);
				compileAction.CommandDescription += $" [{readableArch}]";
			}
			compileAction.StatusDescription = Path.GetFileName(sourceFile.AbsolutePath);
			compileAction.IsClangCompiler = true;

			// Don't farm out creation of pre-compiled headers as it is the critical path task.
			if (compileEnvironment.PrecompiledHeaderAction == PrecompiledHeaderAction.Create)
			{
				compileAction.CanExecuteRemotely = compileEnvironment.AllowRemotelyCompiledPCHs;
			}
			else
			{
				// Don't farm out preprocess actions since they are more or less only IO
				compileAction.CanExecuteRemotely = !compileEnvironment.PreprocessOnly;
			}

			compileAction.ArtifactMode = ArtifactMode.Enabled;
			compileAction.CacheBucket = GetCacheBucket(TargetRules, compileEnvironment);

			if (compileEnvironment.PrecompiledHeaderAction != PrecompiledHeaderAction.None)
			{
				compileAction.ArtifactMode |= ArtifactMode.AbsolutePath; // Unfortunately we require matching absolute paths for pch to be cached
			}

			if (isTidying)
			{
				// clang-tidy writes the dependency file even when the action fails, which would leave the failed action up to date
				compileAction.DeleteProducedItemsOnError = true;

				// --fix rewrites the source files, which a cache hit or a remote helper would not do to the local files
				if (StaticAnalyzerClangTidyFix)
				{
					compileAction.CanExecuteRemotely = false;
					compileAction.ArtifactMode = ArtifactMode.None;

					// clang-tidy reports fixes it cannot write but still exits with 0
					compileAction.FailureOutputPattern = "^error: unable to overwrite file ";
				}
			}

			if ((IsAnalyzing(compileEnvironment) || isTidying) && compileEnvironment.WarningsAsErrors)
			{
				compileAction.ForceWarningsAsError = true;
				compileAction.DeleteProducedItemsOnError = true;
			}

			return compileAction;
		}

		protected override CPPOutput CompileCPPFiles(CppCompileEnvironment compileEnvironment, IEnumerable<FileItem> inputFiles, DirectoryReference outputDir, string moduleName, IActionGraphBuilder graph)
		{
			if (ShouldSkipCompile(compileEnvironment))
			{
				return new CPPOutput();
			}

			List<string> globalArguments = [];

			if (!compileEnvironment.HasSharedResponseFile)
			{
				GetCompileArguments_Global(compileEnvironment, globalArguments);
			}

			// Create a compile action for each source file.
			CPPOutput result = new();
			foreach (FileItem sourceFile in inputFiles)
			{
				CompileCPPFile(compileEnvironment, sourceFile, outputDir, moduleName, graph, globalArguments, result);
			}

			return result;
		}

		/// <summary>
		/// Used by other tools to get the extra arguments to run vanilla clang for a particular platform.
		/// </summary>
		/// <param name="extraArguments">List of extra arguments to add to.</param>
		public virtual void AddExtraToolArguments(IList<string> extraArguments)
		{
		}
	}
}
