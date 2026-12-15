// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;
using Microsoft.Extensions.Logging;
using System.Diagnostics;
using System.Reflection;
using System.Runtime.InteropServices;
using UnrealBuildBase;
using EpicGames.LogMatchers;
using OpenTelemetry.Trace;

namespace UnrealBuildTool
{
	/// <summary>
	/// Information about a module that needs to be passed to the Verse VNI tool for code generation
	/// </summary>
	class VNIModuleInfo
	{
		/// <summary>
		/// Module name
		/// </summary>
		public string ModuleName;
		
		/// <summary>
		/// Build-unique name that will be visible to end-users in public contexts.
		/// </summary>
		public string PublicName;

		/// <summary>
		/// Name of plugin this module belongs to, "Engine" or "Game"
		/// </summary>
		public string MountPointName;

		/// <summary>
		/// Verse path of the root Verse module associated with this build module
		/// </summary>
		public string VersePath;

		/// <summary>
		/// If Verse code associated with this module is allowed to be seen by users outside of Epic
		/// </summary>
		public VerseScope VerseScope;

		/// <summary>
		/// Path to the module rules file
		/// </summary>
		public FileReference ModuleRulesFile;

		/// <summary>
		/// Directory where the Verse package is located
		/// </summary>
		public DirectoryReference VerseDirectory => DirectoryReference.Combine(ModuleRulesFile.Directory, "Verse");

		/// <summary>
		/// Names of modules with Verse code that this module's Verse code depends on
		/// </summary>
		public List<string> VerseDependencies;

		/// <summary>
		/// Directory containing generated code
		/// </summary>
		public DirectoryItem GeneratedCodeDirectory;

		/// <summary>
		/// If true, non-imported native types need VNI generated code.  Otherwise UHT generated code is used.
		/// </summary>
		public bool EnableVNI;

		public VNIModuleInfo(
			string moduleName,
			string publicName,
			string mountPointName,
			string versePath,
			VerseScope verseScope,
			FileReference moduleRulesFile,
			List<string> verseDependencies,
			DirectoryItem generatedCodeDirectory,
			bool enableVNI)
		{
			ModuleName = moduleName;
			PublicName = publicName;
			MountPointName = mountPointName;
			VersePath = versePath;
			VerseScope = verseScope;
			ModuleRulesFile = moduleRulesFile;
			VerseDependencies = verseDependencies;
			GeneratedCodeDirectory = generatedCodeDirectory;
			EnableVNI = enableVNI;
		}

		public VNIModuleInfo(BinaryArchiveReader reader)
		{
			ModuleName = reader.ReadString()!;
			PublicName = reader.ReadString()!;
			MountPointName = reader.ReadString()!;
			VersePath = reader.ReadString()!;
			VerseScope = (VerseScope)reader.ReadInt()!;
			ModuleRulesFile = reader.ReadFileReference();
			GeneratedCodeDirectory = reader.ReadDirectoryItem()!;
			EnableVNI = reader.ReadBool();
			VerseDependencies = reader.ReadList(() => reader.ReadString())!;
		}

		public void Write(BinaryArchiveWriter writer)
		{
			writer.WriteString(ModuleName);
			writer.WriteString(PublicName);
			writer.WriteString(MountPointName);
			writer.WriteString(VersePath);
			writer.WriteInt((int)VerseScope);
			writer.WriteFileReference(ModuleRulesFile);
			writer.WriteDirectoryItem(GeneratedCodeDirectory);
			writer.WriteBool(EnableVNI);
			writer.WriteList(VerseDependencies, x => writer.WriteString(x));
		}

		public override string ToString()
		{
			return ModuleName;
		}
	}

	/// <summary>
	/// This handles all running of the VNI tool
	/// </summary>
	class VNIExecution
	{
		// Temporary data structure to build the VNI module dependency tree
		class GatheredModule
		{
			public GatheredModule(UEBuildModule module, string mountPointName)
			{
				Module = module;
				MountPointName = mountPointName;
			}

			public UEBuildModule Module;
			public string MountPointName;

			public HashSet<string> PublicVerseDependencies = []; // Other modules that have Verse that this module depends on
			public HashSet<string> PrivateVerseDependencies = []; // Other modules that have Verse that this module depends on

		};

		public static void SetupVNIModules(IEnumerable<UEBuildModuleCPP> buildModules, out List<VNIModuleInfo> vniModules)
		{
			Dictionary<string, GatheredModule> gatheredModules = [];

			foreach (UEBuildModule module in buildModules)
			{
				GatherModuleRecursively(module, gatheredModules);
			}

			foreach (KeyValuePair<string, GatheredModule> verseModule in gatheredModules)
			{
				if (verseModule.Value.Module is UEBuildModuleCPP module)
				{
					if (module.HasVerse)
					{
						if (!module.Rules.bUsePrecompiled)
						{
							// Add VNI folder
							DirectoryItem generatedCodeDirectoryVNI = DirectoryItem.GetItemByDirectoryReference(module.GeneratedCodeDirectoryVNI!);
							List<FileItem> generatedCppFiles = module.Rules.VerseEnableVNI ? [FileItem.GetItemByFileReference(FileReference.Combine(generatedCodeDirectoryVNI.Location, GetGeneratedFileName(module.Name)))] : [];

							module.GeneratedCppDirectories ??= [];
							module.GeneratedCppDirectories.Add(new(generatedCodeDirectoryVNI, generatedCppFiles));
						}
					}
					else
					{
						// Remove any stale generated code directory
						if (module.GeneratedCodeDirectoryVNI != null && !module.Rules.bUsePrecompiled)
						{
							if (DirectoryReference.Exists(module.GeneratedCodeDirectoryVNI!))
							{
								Directory.Delete(module.GeneratedCodeDirectoryVNI!.FullName, true);
								// Also delete parent directory if now empty
								if (!Directory.EnumerateFileSystemEntries(module.GeneratedCodeDirectory!.FullName).Any())
								{
									Directory.Delete(module.GeneratedCodeDirectory!.FullName, true);
								}
							}
						}
					}
				}
			}

			// Note: The cases asserted by exclamation signs below have been validated previously in GatherModuleRecursively()
			vniModules = [.. gatheredModules
				.Where(x => x.Value.Module.HasVerse)
				.Select(x => new VNIModuleInfo(
					x.Value.Module.Name,
					x.Value.Module.Rules.VerseModulePublicName ?? String.Empty,
					x.Value.MountPointName,
					x.Value.Module.Rules.VersePath!, // We validated this previously
					x.Value.Module.Rules.VerseScope,
					x.Value.Module.RulesFile,
					[.. x.Value.PublicVerseDependencies.Union(x.Value.PrivateVerseDependencies)],
					DirectoryItem.GetItemByDirectoryReference((x.Value.Module as UEBuildModuleCPP)!.GeneratedCodeDirectoryVNI!),
					x.Value.Module.Rules.VerseEnableVNI))];

			// Make sure this collection is stable
			foreach (VNIModuleInfo module in vniModules)
			{
				module.VerseDependencies.Sort(StringComparer.Ordinal);
			}
		}

		static GatheredModule GatherModuleRecursively(UEBuildModule module, Dictionary<string, GatheredModule> gatheredModules)
		{
			// If this module has associated Verse code, make sure it also specifies a Verse path
			if (module.HasVerse)
			{
				if (module.Rules?.VersePath == null)
				{
					throw new BuildException("Module '{0}' has associated Verse code but does not specify a VersePath in its Build.cs file.", module.Name);
				}

				// NOTE: (yiliang.siew) If a module is in a plugin that's marked as client-only, but also contains Verse code, that's not allowed.
				// The reason for this is that Verse is meant to be server-authoritative, and if there are client-only plugins that contain Verse
				// code, that would mean that the server would not be able to have access to that code and would not be able to compile it, nor
				// would code that relies on client-specific functionality be able to execute.
				IEnumerable<TargetType> supportedTargetTypes = module.Rules.GetType().GetCustomAttributes<SupportedTargetTypesAttribute>().SelectMany(x => x.TargetTypes).Distinct();
				// Account for Verse-enabled modules that are not in a plugin.
				if (supportedTargetTypes.Any() && !supportedTargetTypes.Contains(TargetType.Server))
				{
					throw new BuildException("Module '{0}' has associated Verse code but is marked as unsupported on the server. This is unsupported; " +
						"The reason for this is that Verse is meant to be server-authoritative and the server needs to have access to that code in order to " +
						"be able to compile it. Other Verse code that depends on the Verse APIs in this module also wouldn't be able to execute.", module.Name);
				}
				if (module.Rules._plugin != null && module.Rules._plugin.Descriptor.Modules != null)
				{
					PluginInfo? plugin = module.Rules?._plugin;
					ModuleLoadingPhase? currentLoadingPhase = plugin?.Descriptor?.Modules?.FirstOrDefault(x => x.Name == module.Name)?.LoadingPhase;
					if (IsVNIModuleInUnsupportedPhase(module.Name, currentLoadingPhase ?? ModuleLoadingPhase.Default))
					{
						throw new BuildException("Module '{0}' has associated Verse code but is being loaded in an unsupported phase: {1} by plugin {2}. All Verse-enabled modules have to load after `PreDefault`.", module.Name, currentLoadingPhase, plugin?.Name);
					}
					// TODO: This seems really inefficient, but there doesn't seem to be any other way to acquire the necessary information without 
					// getting to the module descriptor.
					bool clientOnly = module.Rules?._plugin.Descriptor.Modules.FirstOrDefault(x => x.Name == module.Name)?.Type == ModuleHostType.ClientOnly;
					if (clientOnly)
					{
						throw new BuildException("Module '{0}' has associated Verse code but its plugin: {1} is also marked as client-only. This is unsupported; " +
							"The reason for this is that Verse is meant to be server-authoritative, and if there are client-only modules that " +
							"contain Verse code, that would mean that the server would not be able to have access to that code and would not be " +
							"able to compile it, nor would code that relies on client-specific functionality be able to execute.", module.Name, module.Rules?._plugin.Name);
					}
				}
			}

			string mountPointName = UHTExecution.GetVerseMountPointForModule(module);
			string modulePackageName = $"{mountPointName}/{module.Name}";
			if (!gatheredModules.TryGetValue(modulePackageName, out GatheredModule? gathered))
			{
				gathered = new GatheredModule(module, mountPointName);
				gatheredModules.Add(modulePackageName, gathered);

				// Only recurse into this module's dependencies if it is a Verse module
				// That means that any module without Verse will stop the search
				if (module.HasVerse)
				{
					if (module.PublicDependencyModules != null)
					{
						foreach (UEBuildModule publicDependency in module.PublicDependencyModules)
						{
							GatheredModule gatheredDependency = GatherModuleRecursively(publicDependency, gatheredModules);
							if (gatheredDependency.Module.HasVerse)
							{
								gathered.PublicVerseDependencies.Add($"{gatheredDependency.MountPointName}/{publicDependency.Name}");
							}
							gathered.PublicVerseDependencies.UnionWith(gatheredDependency.PublicVerseDependencies);
						}
					}

					if (module.PrivateDependencyModules != null)
					{
						foreach (UEBuildModule privateDependency in module.PrivateDependencyModules)
						{
							GatheredModule gatheredDependency = GatherModuleRecursively(privateDependency, gatheredModules);
							if (gatheredDependency.Module.HasVerse)
							{
								gathered.PrivateVerseDependencies.Add($"{gatheredDependency.MountPointName}/{privateDependency.Name}");
							}
							gathered.PrivateVerseDependencies.UnionWith(gatheredDependency.PublicVerseDependencies); // This is correct, private inherits public
						}
					}
				}
			}

			return gathered;
		}

		/// <summary>
		/// Create a Verse vproject file from a list of VNIModuleInfo
		/// </summary>
		static void WriteVNIProjectFile(FileReference filePath, List<VNIModuleInfo> vniModules)
		{
			// Make sure directory exists
			DirectoryReference.CreateDirectory(filePath.Directory);

			// Generate JSON
			using (StreamWriter writer = new(filePath.FullName))
			{
				using EpicGames.Core.JsonWriter outJSON = new(writer);
				outJSON.WriteObjectStart();
				{
					outJSON.WriteArrayStart("packages");
					{
						foreach (VNIModuleInfo info in vniModules)
						{
							outJSON.WriteObjectStart();
							{
								outJSON.WriteObjectStart("desc");
								{
									outJSON.WriteValue("name", $"{info.MountPointName}/{info.ModuleName}");
									outJSON.WriteValue("publicName", $"{info.PublicName}");
									outJSON.WriteValue("dirPath", info.VerseDirectory.FullName);
									outJSON.WriteObjectStart("settings");
									{
										outJSON.WriteValue("versePath", info.VersePath);
										outJSON.WriteValue("verseScope", info.VerseScope.ToString());
										outJSON.WriteArrayStart("dependencyPackages");
										{
											foreach (string dependency in info.VerseDependencies)
											{
												outJSON.WriteValue(dependency);
											}
										}
										outJSON.WriteArrayEnd();
										outJSON.WriteValue("vniDestDir", info.GeneratedCodeDirectory.FullName);
										outJSON.WriteValue("enableVNI", info.EnableVNI);
									}
									outJSON.WriteObjectEnd();
								}
								outJSON.WriteObjectEnd();

								outJSON.WriteValue("readOnly", true);
							}
							outJSON.WriteObjectEnd();
						}
					}
					outJSON.WriteArrayEnd();
				}
				outJSON.WriteObjectEnd();
			}
		}

		/// <summary>
		/// Gets VNI Tool binary path
		/// </summary>
		static FileReference GetVerseCompilerCmdPath()
		{
			string platformSubDir;
			string executableName;
			if (Environment.OSVersion.Platform == PlatformID.Win32NT)
			{
				platformSubDir = "Win64";
				executableName = "VerseCompilerCmd.exe";
			}
			else if (Environment.OSVersion.Platform == PlatformID.MacOSX ||
				RuntimeInformation.IsOSPlatform(OSPlatform.OSX))
			{
				platformSubDir = "Mac";
				executableName = "VerseCompilerCmd";
			}
			else if (Environment.OSVersion.Platform == PlatformID.Unix)
			{
				platformSubDir = "Linux";
				executableName = "VerseCompilerCmd";
			}
			else
			{
				throw new BuildException("Unsupported platform {0}", Environment.OSVersion.Platform.ToString());
			}

			DirectoryReference binariesDirectory = DirectoryReference.Combine(Unreal.EngineDirectory, "Binaries");
			return FileReference.Combine(binariesDirectory, platformSubDir, executableName);
		}

		/// <summary>
		/// Returns the name of the file the VNI tool will write into a module's generated code directory.
		/// </summary>
		/// <param name="moduleName">Module to return the output file name for</param>
		static string GetGeneratedFileName(string moduleName) => moduleName + ".package.gen.cpp";

		public static void PrepopulateDirectoryCache(TargetMakefile makefile)
		{
			Parallel2.ForEach(makefile.VNIModules, mi =>
			{
				DirectoryReference.CreateDirectory(mi.GeneratedCodeDirectory.Location);
				mi.GeneratedCodeDirectory.PrepopulateCache(mi.EnableVNI ? [GetGeneratedFileName(mi.ModuleName)] : []);
			});
		}

		static void ResetCachedVNIInfo(List<VNIModuleInfo> vniModules)
		{
			foreach (VNIModuleInfo moduleInfo in vniModules)
			{
				moduleInfo.GeneratedCodeDirectory.ResetCachedInfo();
			}
		}

		public static void WaitForExecution(Task executionTask, TargetMakefile makefile)
		{
			using TelemetrySpan _ = UbtTracer.StartActiveSpan("VNIWait");
			executionTask.Wait();
			ResetCachedVNIInfo(makefile.VNIModules);
		}

		/// <summary>
		/// Runs the precompiled VNI tool
		/// Since the VNI tool performs extensive file date/manifest checking already we're not spending time here
		/// determining if it should be run in the first place, but run it _always_
		/// </summary>
		public static void ExecuteVNITool(TargetMakefile makefile, TargetDescriptor targetDescriptor, ILogger logger, bool resetDirectoryCache = true)
		{
			using TelemetrySpan _ = UbtTracer.StartActiveSpan("VNI");

			// Write vproject file
			FileReference vniProjectLocation = FileReference.Combine(makefile.ProjectIntermediateDirectoryNoArch.ParentDirectory!, "VNI.vproject");
			WriteVNIProjectFile(vniProjectLocation, makefile.VNIModules);

			DirectoryReference baseDir = makefile.ExecutableFile.Directory;
			string? relativeBaseDir = UEBuildTarget.GetRelativeBaseDir(makefile.ExecutableFile.Directory, targetDescriptor.Platform);
			if (relativeBaseDir != null)
			{
				// Copy the logic from UEBuildTarget.SetupGlobalEnvironment ~ln 3645 that defines UE_RELATIVE_BASE_DIR to make the BaseDir relative to the Engine directory
				// This ensures that the source file gathering can always use FPlatformProcess:BaseDir reliably since it has UE_RELATIVE_BASE_DIR baked in
				baseDir = DirectoryReference.Combine(makefile.ExecutableFile.Directory, relativeBaseDir);
			}

			// We pass BaseDir to the tool, so the directory needs to exist.
			DirectoryReference.CreateDirectory(baseDir);

			// Invoke the VNI tool
			FileReference path = GetVerseCompilerCmdPath();

			System.Diagnostics.Stopwatch s = new();
			s.Start();
			string useVerseBPVMArg = makefile.UseVerseBPVM ? " -useVerseBPVM" : "";
			DateTime startTimeUtc = DateTime.UtcNow;
			int result = RunExternalNativeExecutable(path, $"\"{vniProjectLocation}\" -module=VerseNativeInterfaceGen -basedir=\"{baseDir}\"{useVerseBPVMArg} -log", logger);
			if (result != 0)
			{
				logger.LogError("error: VNI code generation for {Target} failed with exit code {ExitCode} (0x{ExitCodeHex})", targetDescriptor.Name, result, ((uint)result).ToString("X8"));
				// A signal exit (128+N) on Mac usually means the tool died without writing anything
				// to stdout/stderr; the system crash reporter is then the best source of a callstack.
				if (result > 128 && RuntimeInformation.IsOSPlatform(OSPlatform.OSX))
				{
					PrintMacCrashReports(path, startTimeUtc, logger);
				}
				throw new CompilationResultException(CompilationResult.OtherCompilationError);
			}
			// We need to reset the cache of all generated VNI files to force them to update now that we're done.
			if (resetDirectoryCache)
			{
				ResetCachedVNIInfo(makefile.VNIModules);
			}
			s.Stop();
			logger.LogInformation("VNI code generated for {Target} in {Time} seconds", targetDescriptor.Name, s.Elapsed.TotalSeconds);
		}

		public static Task RunVNIAsync(IEnumerable<UEBuildModuleCPP> modulesToGenerateHeadersFor, TargetMakefile makefile, TargetDescriptor targetDescriptor, ILogger logger, bool resetDirectoryCache = true)
		{
			return Task.Run(() =>
			{
				// Prepare cached data for VNI header generation
				using (UbtTracer.StartActiveSpan("UHTExecution.SetupVNIModules()"))
				{
					SetupVNIModules(modulesToGenerateHeadersFor, out makefile.VNIModules);
				}

				// NOTE: Even in Gather mode, we need to run VNI to make sure the files exist for the static action graph to be setup correctly.  This is because VNI generates .cpp
				// files that are injected as top level prerequisites.  If VNI only emitted included header files, we wouldn't need to run it during the Gather phase at all.
				if (makefile.VNIModules.Count > 0)
				{
					using (UbtTracer.StartActiveSpan("ExternalExecution.ExecuteVNITool()"))
					{
						ExecuteVNITool(makefile, targetDescriptor, logger, resetDirectoryCache);
					}
				}
			});
		}

		/// <summary>
		/// Echo any macOS crash reports written for the given executable since StartTimeUtc into the log.
		/// The system crash reporter writes a symbolicated report to Library/Logs/DiagnosticReports, which
		/// is often the only record of a callstack on a build machine.
		/// </summary>
		static void PrintMacCrashReports(FileReference exePath, DateTime startTimeUtc, ILogger logger)
		{
			// The crash report is written asynchronously after the process dies; give it time to appear.
			logger.LogInformation("Pausing before checking for crash reports...");
			System.Threading.Thread.Sleep(TimeSpan.FromSeconds(10));

			string processName = exePath.GetFileNameWithoutAnyExtensions();
			List<FileInfo> reportFileInfos = MacCrashReportUtils.FindCrashReports(startTimeUtc, processName);
			if (reportFileInfos.Count == 0)
			{
				logger.LogInformation("No crash reports found for {ProcessName} in Library/Logs/DiagnosticReports", processName);
				return;
			}

			MacCrashReportUtils.LogCrashReports(reportFileInfos, logger);
		}

		/// <summary>
		/// Run an external native executable (and capture the output), given the executable path and the commandline.
		/// </summary>
		public static int RunExternalNativeExecutable(FileReference exePath, string commandline, ILogger logger)
		{
			logger.LogDebug("RunExternalExecutable {ExePathFullName} {Commandline}", exePath.FullName, commandline);

			using LogEventParser parser = new(logger);
			parser.AddMatchers(LogMatcherCollections.UBTMatchers);
			object parserLock = new();

			void PrintProcessOutput(DataReceivedEventArgs args)
			{
				// DataReceivedEventHandler fires with null when the stream closes; ignore those.
				if (!String.IsNullOrEmpty(args.Data))
				{
					lock (parserLock)
					{
						parser.WriteLine(args.Data);
					}
				}
			}

			using Process gameProcess = new();
			gameProcess.StartInfo.FileName = exePath.FullName;
			gameProcess.StartInfo.Arguments = commandline;
			gameProcess.StartInfo.UseShellExecute = false;
			gameProcess.StartInfo.RedirectStandardOutput = true;
			gameProcess.StartInfo.RedirectStandardError = true;
			gameProcess.OutputDataReceived += (s, e) => PrintProcessOutput(e);
			gameProcess.ErrorDataReceived += (s, e) => PrintProcessOutput(e);
			gameProcess.Start();
			gameProcess.BeginOutputReadLine();
			gameProcess.BeginErrorReadLine();
			gameProcess.WaitForExit();

			// Flush any buffered (e.g. incomplete multi-line match) output before the parser is disposed,
			// so crash/assert tail output from the child process is not lost.
			lock (parserLock)
			{
				parser.Flush();
			}

			return gameProcess.ExitCode;
		}

		/// <summary>
		/// If a module _could_ have VNI - we cannot allow it to have an earlier loading phase than `Solaris` or `VerseNative`, because 
		/// we rely on those being initialized first and having their `StartupModule` procs called so that they can correctly register and load the packages of VNI plugins.
		/// </summary>
		static bool IsVNIModuleInUnsupportedPhase(in string moduleName, ModuleLoadingPhase phase)
		{
			// We allow certain modules through no matter what phase they are in.
			switch (moduleName)
			{
				case "Solaris":
				case "VersePredicts":
				case "SolarisRuntimeTests":
					return false;
				default:
					break;
			}

			// Note: ModuleLoadingPhase enum is not in numeric order so we must list out the invalid phases manually.
			switch (phase)
			{
				case ModuleLoadingPhase.EarliestPossible:
				case ModuleLoadingPhase.PostConfigInit:
				case ModuleLoadingPhase.PostSplashScreen:
				case ModuleLoadingPhase.PreEarlyLoadingScreen:
				case ModuleLoadingPhase.PreLoadingScreen:
				case ModuleLoadingPhase.PreDefault:
					return true;
				default:
					return false;
			}
		}
	}
}
