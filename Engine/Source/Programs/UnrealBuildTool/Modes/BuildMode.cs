// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Concurrent;
using System.Collections.Immutable;
using System.Diagnostics;
using System.Text;
using EpicGames.Core;
using Microsoft.Extensions.Logging;
using OpenTelemetry.Trace;
using UnrealBuildBase;
using UnrealBuildTool.Executors;

namespace UnrealBuildTool
{
	/// <summary>
	/// Options controlling how a target is built
	/// </summary>
	[Flags]
	enum BuildOptions
	{
		/// <summary>
		/// Default options
		/// </summary>
		None = 0,

		/// <summary>
		/// Don't build anything, just do target setup and terminate
		/// </summary>
		SkipBuild = 1,

		/// <summary>
		/// Just output a list of XGE actions; don't build anything
		/// </summary>
		XGEExport = 2,

		/// <summary>
		/// Fail if any engine files would be modified by the build
		/// </summary>
		NoEngineChanges = 4,
	}

	/// <summary>
	/// Builds a target
	/// </summary>
	internal sealed class BuildMode : IToolMode<BuildMode>
	{
		public static string Name => "Build";
		public static ToolModeOptions Options => ToolModeOptions.XmlConfig | ToolModeOptions.BuildPlatforms | ToolModeOptions.SingleInstance | ToolModeOptions.StartPrefetchingEngine | ToolModeOptions.ShowExecutionTime | ToolModeOptions.UseStartupTraceListener;
		public static string? BaseLogName => "Log";

		/// <summary>
		/// Whether to skip checking for files identified by the junk manifest.
		/// </summary>
		[XmlConfigFile(Name = "bIgnoreJunk")]
		[CommandLine("-IgnoreJunk")]
		public bool IgnoreJunk = false;

		/// <summary>
		/// Skip building; just do setup and terminate.
		/// </summary>
		[CommandLine("-SkipBuild")]
		public bool SkipBuild = false;

		/// <summary>
		/// Skip pre build targets; just do the main target.
		/// </summary>
		[CommandLine("-SkipPreBuildTargets")]
		public bool SkipPreBuildTargets = false;

		/// <summary>
		/// Whether we should just export the XGE XML and pretend it succeeded
		/// </summary>
		[CommandLine("-XGEExport")]
		public bool RunXGEExport = false;

		/// <summary>
		/// Do not allow any engine files to be output (used by compile on startup functionality)
		/// </summary>
		[CommandLine("-NoEngineChanges")]
		public bool NoEngineChanges = false;

		/// <summary>
		/// Whether we should just export the outdated actions list
		/// </summary>
		[CommandLine("-WriteOutdatedActions=")]
		public FileReference? WriteOutdatedActionsFile = null;

		/// <summary>
		/// An optional directory to copy crash dump files into
		/// </summary>
		[CommandLine("-SaveCrashDumps=")]
		public DirectoryReference? SaveCrashDumpDirectory = null;

		/// <summary>
		/// If specified, then only this type of action will execute
		/// </summary>
		[CommandLine("-ActionTypeFilter=")]
		public string? ActionTypeFilter = null;

		/// <summary>
		/// Main entry point
		/// </summary>
		/// <param name="arguments">Command-line arguments</param>
		/// <returns>One of the values of ECompilationResult</returns>
		/// <param name="logger"></param>
		public async Task<int> ExecuteAsync(CommandLineArguments arguments, ILogger logger)
		{
			arguments.ApplyTo(this);

			// Grab the environment.
			UnrealBuildTool.InitialEnvironment = Environment.GetEnvironmentVariables();
			if (UnrealBuildTool.InitialEnvironment.Count < 1)
			{
				throw new BuildException("Environment could not be read");
			}

			// Read the XML configuration files
			XmlConfig.ApplyTo(this);

			// Apply to architecture configs that need to read commandline arguments and didn't have the Arguments passed in during construction
			foreach (UnrealArchitectureConfig config in UnrealArchitectureConfig.AllConfigs())
			{
				arguments.ApplyTo(config);
			}

			// Create the build configuration object, and read the settings
			BuildConfiguration buildConfiguration = new();
			XmlConfig.ApplyTo(buildConfiguration);
			arguments.ApplyTo(buildConfiguration);

			// Check the root path length isn't too long
			if (BuildHostPlatform.Current.Platform == UnrealTargetPlatform.Win64 && Unreal.RootDirectory.FullName.Length > buildConfiguration.MaxRootPathLength)
			{
				logger.LogWarning("Running from a path with a long directory name (\"{Path}\" = {NumChars} characters). Root paths shorter than {MaxChars} characters are recommended to avoid exceeding maximum path lengths on Windows.", Unreal.RootDirectory, Unreal.RootDirectory.FullName.Length, buildConfiguration.MaxRootPathLength);
			}

			// now that we know the available platforms, we can delete other platforms' junk. if we're only building specific modules from the editor, don't touch anything else (it may be in use).
			if (!IgnoreJunk && !Unreal.IsEngineInstalled())
			{
				using (UbtTracer.StartActiveSpan("DeleteJunk()"))
				{
					JunkDeleter.DeleteJunk(logger);
				}
			}

			bool warnOnNoPartition = false;
#if DEBUG
			warnOnNoPartition = true; // Pvs target writes three files that is not covered by partition
#endif

			CppDependencyCache cppDependencyCache = new();
			FileHashCache fileHashCache = new(warnOnNoPartition, true);
			List<Task> tasks = [];
			ActionExecutor? executor = null;

			// Parse and build the targets
			try
			{
				List<TargetDescriptor> targetDescriptors;

				// Parse all the target descriptors
				using (UbtTracer.StartActiveSpan("TargetDescriptor.ParseCommandLine()"))
				{
					targetDescriptors = TargetDescriptor.ParseCommandLine(arguments, buildConfiguration, logger);

					// Handle BuildConfiguration arguments nested inside -Target= args
					targetDescriptors.ForEach(x => x.AdditionalArguments.ApplyTo(buildConfiguration));
				}

				string targetList = String.Join(", ", targetDescriptors.Select(x => $"{x.Name} {x.Platform} {x.Configuration}"));
				EpicGames.UBA.ITrace.GlobalTrace?.UpdateTitle($"Building {targetList} in {Unreal.RootDirectory}");

				// Clean any target that wanted to be cleaned before being rebuilt
				if (targetDescriptors.Any(d => d.Rebuild))
				{
					CleanMode cleanMode = new();
					cleanMode.SkipPreBuildTargets = SkipPreBuildTargets;
					cleanMode.Clean([.. targetDescriptors.Where(d => d.Rebuild)], buildConfiguration, logger);
				}

				// If we're using the UBA executor (very likely), we want to get a headstart on creating it, so it'll be ready when it needs it.
				// Based on not-particularly-rigorous profiling, this saves maybe ~0.4s per execution of UBT by doing this here -
				// enough to justify this slightly ugly pre-creation logic.
				executor = ExecutorFactory.Instance.PrecreateExecutor(buildConfiguration, targetDescriptors, logger);

				// Handle remote builds
				for (int idx = 0; idx < targetDescriptors.Count; ++idx)
				{
					TargetDescriptor targetDesc = targetDescriptors[idx];
					if (RemoteMac.HandlesTargetPlatform(targetDesc.Platform))
					{
						FileReference baseLogFile = Log.OutputFile ?? FileReference.Combine(UnrealBuildToolLogging.LogDirectory, BaseLogName!);
						FileReference remoteLogFile = FileReference.Combine(baseLogFile.Directory, baseLogFile.GetFileNameWithoutExtension() + "_Remote.txt");

						int remoteIniIndex = targetDesc.AdditionalArguments.FindIndex(x => x.StartsWith("-remoteini=", StringComparison.OrdinalIgnoreCase));
						string? remoteIni = remoteIniIndex == -1 ? null : new string(targetDesc.AdditionalArguments[remoteIniIndex].Substring(11));
						RemoteMac remoteMac = new(targetDesc.ProjectFile, logger, remoteIni);
						if (!remoteMac.Build(targetDesc, remoteLogFile, SkipPreBuildTargets, logger))
						{
							return (int)CompilationResult.Unknown;
						}

						targetDescriptors.RemoveAt(idx--);
					}
				}

				// Handle local builds
				if (targetDescriptors.Count > 0)
				{
					// Get a set of all the project directories
					HashSet<DirectoryReference> projectDirs = [];
					foreach (TargetDescriptor targetDesc in targetDescriptors)
					{
						if (targetDesc.ProjectFile != null)
						{
							DirectoryReference projectDirectory = targetDesc.ProjectFile.Directory;
							Task task = FileMetadataPrefetch.QueueProjectDirectory(projectDirectory);
							projectDirs.Add(projectDirectory);
						}

						// print out SDK info for only the platforms that are being compiled
						UEBuildPlatformSDK.GetSDKForPlatform(targetDesc.Platform.ToString())?.PrintSDKInfoAndReturnValidity();
					}

					// Get all the build options
					BuildOptions options = BuildOptions.None;
					if (SkipBuild)
					{
						options |= BuildOptions.SkipBuild;
					}
					if (RunXGEExport)
					{
						options |= BuildOptions.XGEExport;
					}
					if (NoEngineChanges)
					{
						options |= BuildOptions.NoEngineChanges;
					}

					// Create the working set provider per group.
					using (ISourceFileWorkingSet workingSet = SourceFileWorkingSet.Create(Unreal.RootDirectory, projectDirs, logger))
					{
						List<List<(TargetDescriptor, TargetMakefile)>> targetsPasses = CreateMakefiles(buildConfiguration, targetDescriptors, workingSet, logger, true, false, tasks, cppDependencyCache, fileHashCache);
						if (fileHashCache.HasErrors)
						{
							throw new BuildException("FileHashCache had errors");
						}

						bool usedExecutor = false;
						foreach (List<(TargetDescriptor, TargetMakefile)> pass in targetsPasses)
						{
							// We need a fresh executor for each pass, as each one is only expected to have its ExecuteAsync method called once.
							if (usedExecutor)
							{
								if (executor != null)
								{
									await executor.DisposeAsync();
								}
								executor = ExecutorFactory.Instance.PrecreateExecutor(buildConfiguration, targetDescriptors, logger);
							}

							await BuildAsync(pass, buildConfiguration, options, WriteOutdatedActionsFile, cppDependencyCache, logger, ActionTypeFilter, executor);
							usedExecutor = true;
						}
					}
				}
			}
			finally
			{
				if (executor != null)
				{
					await executor.DisposeAsync();
				}

				// Check if anything failed during our run, and act accordingly.
				ProcessCoreDumps(SaveCrashDumpDirectory, logger);

				await Task.WhenAll([.. tasks]);

				// Save all the caches
				using (UbtTracer.StartActiveSpan("Saving caches"))
				{
					await fileHashCache.SaveAllAsync(logger);
					SourceFileMetadataCache.SaveAll();
					cppDependencyCache.SaveAll();
				}
			}
			return 0;
		}

		/// <summary>
		/// Creates scripts for executing the init scripts (only supported on project descriptors)
		/// </summary>
		/// <param name="targetDescriptor">The current target</param>
		/// <returns>List of created script files</returns>
		public static FileReference[] CreateInitScripts(TargetDescriptor targetDescriptor)
		{
			if (targetDescriptor.ProjectFile == null)
			{
				return [];
			}

			ProjectDescriptor projectDescriptor = ProjectDescriptor.FromFile(targetDescriptor.ProjectFile);
			List<string[]> initCommandBatches = [];

			if (projectDescriptor != null && projectDescriptor.InitSteps != null)
			{
				if (projectDescriptor.InitSteps.TryGetCommands(BuildHostPlatform.Current.Platform, out string[]? commands))
				{
					initCommandBatches.Add(commands);
				}
			}

			if (initCommandBatches.Count == 0)
			{
				return [];
			}

			DirectoryReference projectDirectory = DirectoryReference.FromFile(targetDescriptor.ProjectFile);
			string platformIntermediateFolder = UEBuildTarget.GetPlatformIntermediateFolder(targetDescriptor.Platform, targetDescriptor.Architectures, false);

			DirectoryReference projectIntermediateDirectory = DirectoryReference.Combine(projectDirectory, platformIntermediateFolder, targetDescriptor.Name, targetDescriptor.Configuration.ToString());

			return WriteInitScripts(targetDescriptor, projectIntermediateDirectory, "Init", initCommandBatches);
		}

		/// <summary>
		/// Write scripts containing the custom build steps for the host platform
		/// </summary>
		/// <param name="targetDescriptor">The current target</param>
		/// <param name="directory">The output directory for the scripts</param>
		/// <param name="filePrefix">Bare prefix for all the created script files</param>
		/// <param name="commandBatches">List of custom build steps</param>
		/// <returns>List of created script files</returns>
		private static FileReference[] WriteInitScripts(TargetDescriptor targetDescriptor, DirectoryReference directory, string filePrefix, List<string[]> commandBatches)
		{
			List<FileReference> scriptFiles = [];
			foreach (string[] commandBatch in commandBatches)
			{
				// Find all the standard variables
				Dictionary<string, string> variables = GetTargetVariables(targetDescriptor);

				// Get the output path to the script
				string scriptExtension = OperatingSystem.IsWindows() ? ".bat" : ".sh";
				FileReference scriptFile = FileReference.Combine(directory, String.Format("{0}-{1}{2}", filePrefix, scriptFiles.Count + 1, scriptExtension));

				// Write it to disk
				List<string> contents = [];
				if (OperatingSystem.IsWindows())
				{
					contents.Insert(0, "@echo off");
				}
				foreach (string command in commandBatch)
				{
					contents.Add(Utils.ExpandVariables(command, variables));
				}
				if (!DirectoryReference.Exists(scriptFile.Directory))
				{
					DirectoryReference.CreateDirectory(scriptFile.Directory);
				}
				FileReference.WriteAllLines(scriptFile, contents);

				// Add the output file to the list of generated scripts
				scriptFiles.Add(scriptFile);
			}
			return [.. scriptFiles];
		}

		/// <summary>
		/// Gets a list of variables that can be expanded in paths referenced by this target
		/// </summary>
		/// <param name="targetDescriptor">The current target</param>
		/// <returns>Map of variable names to values</returns>
		private static Dictionary<string, string> GetTargetVariables(TargetDescriptor targetDescriptor)
		{
			Dictionary<string, string> variables = [];
			variables.Add("RootDir", Unreal.RootDirectory.FullName);
			variables.Add("EngineDir", Unreal.EngineDirectory.FullName);
			variables.Add("TargetName", targetDescriptor.Name);
			variables.Add("TargetPlatform", targetDescriptor.Platform.ToString());
			variables.Add("TargetArchitectures", targetDescriptor.Architectures.ToString());
			variables.Add("TargetConfiguration", targetDescriptor.Configuration.ToString());
			if (targetDescriptor.ProjectFile != null)
			{
				variables.Add("ProjectDir", targetDescriptor.ProjectFile.Directory.FullName);
				variables.Add("ProjectFile", targetDescriptor.ProjectFile.FullName);
			}
			if (BuildVersion.TryRead(BuildVersion.GetDefaultFileName(), out BuildVersion? version))
			{
				variables.Add("EngineVersion", String.Format("{0}.{1}.{2}", version.MajorVersion, version.MinorVersion, version.PatchVersion));
			}
			return variables;
		}

		/// <summary>
		/// Build a list of targets
		/// </summary>
		/// <param name="targetDescriptors">Target descriptors</param>
		/// <param name="buildConfiguration">Current build configuration</param>
		/// <param name="workingSet">The source file working set</param>
		/// <param name="options">Additional options for the build</param>
		/// <param name="writeOutdatedActionsFile">Files to write the list of outdated actions to (rather than building them)</param>
		/// <param name="cppDependencyCache"></param>
		/// <param name="logger">Logger for output</param>
		/// <param name="actionTypeFilter">If specified, only actions of this type will be run</param>
		/// <returns>Result from the compilation</returns>
		public static async Task BuildAsync(List<TargetDescriptor> targetDescriptors, BuildConfiguration buildConfiguration, ISourceFileWorkingSet workingSet, BuildOptions options, FileReference? writeOutdatedActionsFile, CppDependencyCache cppDependencyCache, ILogger logger, string? actionTypeFilter = null)
		{
			List<Task> tasks = [];
			try
			{
				List<List<(TargetDescriptor, TargetMakefile)>> targetsPasses = CreateMakefiles(buildConfiguration, targetDescriptors, workingSet, logger, true, true, tasks, cppDependencyCache, new(false, true));
				foreach (List<(TargetDescriptor, TargetMakefile)> targets in targetsPasses)
				{
					await BuildAsync(targets, buildConfiguration, options, writeOutdatedActionsFile, cppDependencyCache, logger, actionTypeFilter, null);
				}
			}
			finally
			{
				await Task.WhenAll([.. tasks]);
			}
		}

		/// <summary>
		/// Build a list of targets with a given set of makefiles.
		/// </summary>
		/// <param name="targets">Targets</param>
		/// <param name="buildConfiguration">Current build configuration</param>
		/// <param name="options">Additional options for the build</param>
		/// <param name="writeOutdatedActionsFile">Files to write the list of outdated actions to (rather than building them)</param>
		/// <param name="logger">Logger for output</param>
		/// <param name="actionTypeFilter">If specified, only actions of this type will be run</param>
		/// <param name="cppDependencyCache"></param>
		/// <param name="executor"></param>
		/// <returns>Result from the compilation</returns>
		internal static async Task BuildAsync(List<(TargetDescriptor Descriptor, TargetMakefile Makefile)> targets, BuildConfiguration buildConfiguration, BuildOptions options, FileReference? writeOutdatedActionsFile, CppDependencyCache cppDependencyCache, ILogger logger, string? actionTypeFilter = null, ActionExecutor? executor = null)
		{
			List<TargetDescriptor> targetDescriptors = [.. targets.Select(t => t.Descriptor)];
			TargetMakefile[] makefiles = [.. targets.Select(t => t.Makefile)];

			// The errors themselves were logged when the makefile was created or loaded. IWYU builds are how include order gets fixed, so they
			// aren't stopped. A single-file compile of source files is only stopped by errors in those files; any other request, such as a
			// header that compiles the files including it, is checked like a full build.
			int sourceValidationErrorCount = 0;
			foreach ((TargetDescriptor descriptor, TargetMakefile makefile) in targets)
			{
				if (descriptor.IntermediateEnvironment == UnrealIntermediateEnvironment.IWYU || makefile.SourceValidationErrorFiles.Count == 0)
				{
					continue;
				}
				List<FileItem> specificFiles = [.. descriptor.SpecificFilesToCompile.Select(FileItem.GetItemByFileReference)];
				HashSet<FileItem> sourceFiles = specificFiles.Count > 0 ? [.. makefile.DirectoryToSourceFiles.Values.SelectMany(x => x).Select(x => x.SourceFileItem!)] : [];
				sourceValidationErrorCount += specificFiles.Count > 0 && specificFiles.All(sourceFiles.Contains)
					? specificFiles.Count(makefile.SourceValidationErrorFiles.Contains)
					: makefile.SourceValidationErrorFiles.Count;
			}
			if (sourceValidationErrorCount > 0)
			{
				throw new BuildException("{0} source file(s) with errors reported above must be fixed before building. CppCompileWarningSettings.FirstIncludeWarningLevel and NonInlinedGenCppWarningLevel in a module's Build.cs control how these are reported.", sourceValidationErrorCount);
			}

			// Execute the build
			if ((options & BuildOptions.SkipBuild) == 0)
			{
				// Create the C++ dependency cache
				for (int targetIdx = 0; targetIdx < targets.Count; targetIdx++)
				{
					cppDependencyCache.Mount(targets[targetIdx].Descriptor, makefiles[targetIdx].TargetType, logger);
				}

				// Create the action history, and load its layers while the action graph is prepared
				ActionHistory history = new();
				foreach (TargetDescriptor targetDescriptor in targetDescriptors)
				{
					if (targetDescriptor.ProjectFile != null)
					{
						history.Mount(targetDescriptor.ProjectFile.Directory);
					}
				}
				// Single file and module builds only check some of the actions, so they load just the layers those actions need
				Task preloadHistoryTask = Task.CompletedTask;
				if (targetDescriptors.All(x => x.SpecificFilesToCompile.Count == 0 && x.OnlyModuleNames.Count == 0))
				{
					preloadHistoryTask = Task.Run(() =>
					{
						using TelemetrySpan _ = UbtTracer.StartActiveSpan("Reading action history");
						history.PreloadLayers(makefiles.SelectMany(x => x.Actions).SelectMany(x => x.ProducedItems), logger);
					});
				}

				using TelemetrySpan actionGraphTimer = UbtTracer.StartActiveSpan($"Preparing ActionGraph");
				// Make sure that none of the actions conflict with any other (producing output files differently, etc...)
				using (UbtTracer.StartActiveSpan("ActionGraph.CheckForConflicts"))
				{
					// TODO: Skipping conflicts for WriteMetadata is a hack to maintain parity with the BuildGraph executor which allowed
					// exporting mulitple conflicing WriteMetadata actions.
					// This is technically buggy behavior and should be properly fixed in UEBuildTarget.cs
					IEnumerable<IExternalAction> checkActions = targets.Select(t => t.Makefile).SelectMany(x => x.Actions).Where(x => !x.IgnoreConflicts());
					ActionGraph.CheckForConflicts(checkActions, logger);
				}

				// Check we don't exceed the nominal max path length
				using (UbtTracer.StartActiveSpan("ActionGraph.CheckPathLengths"))
				{
					ActionGraph.CheckPathLengths(buildConfiguration, targets.Select(t => t.Makefile).SelectMany(x => x.Actions), logger);
				}

				HashSet<FileItem> mergedOutputItems = [];

				// Create a QueuedAction instance for each action in the makefiles
				List<LinkedAction>[] queuedActions = new List<LinkedAction>[targets.Count];
				for (int idx = 0; idx < targets.Count; idx++)
				{
					TargetDescriptor targetDescriptor = targets[idx].Descriptor;
					TargetMakefile makefile = targets[idx].Makefile;

					queuedActions[idx] = makefile.Actions.ConvertAll(x => new LinkedAction(x, targetDescriptor));

					(ImmutableArray<FileItem> producedItems, ImmutableArray<LinkedAction> producedActions) =
						HandleSpecificFileActions(buildConfiguration,  targetDescriptor, makefile, queuedActions[idx], logger);
					queuedActions[idx].AddRange(producedActions);
					mergedOutputItems.UnionWith(producedItems);
				}

				// Clean up any previous hot reload runs, and reapply the current state if it's already active
				Dictionary<FileReference, FileReference>? initialPatchedOldLocationToNewLocation = null;
				for (int targetIdx = 0; targetIdx < targets.Count; targetIdx++)
				{
					initialPatchedOldLocationToNewLocation = HotReload.Setup(targets[targetIdx].Descriptor, targets[targetIdx].Makefile, queuedActions[targetIdx], buildConfiguration, logger);
				}

				// Merge the action graphs together
				List<LinkedAction> mergedActions;
				if (targetDescriptors.Count == 1)
				{
					mergedActions = queuedActions[0];
				}
				else
				{
					mergedActions = MergeActionGraphs(targetDescriptors, queuedActions);
				}

				// Gather all the prerequisite actions that are part of the targets
				for (int targetIdx = 0; targetIdx < targetDescriptors.Count; targetIdx++)
				{
					GatherOutputItems(targetDescriptors[targetIdx], makefiles[targetIdx], mergedOutputItems);
				}

				// Link all the actions together (No need sorting, we'll do that later again)
				ActionGraph.Link(mergedActions, logger, sort: false);

				// Get all the actions that are prerequisites for these targets. This forms the list of actions that we want executed.
				List<LinkedAction> prerequisiteActions = ActionGraph.GatherPrerequisiteActions(mergedActions, mergedOutputItems);

				// Wait for cpp dependencies task to finish
				cppDependencyCache.WaitAsync();

				// Pre-process module interfaces to generate dependency files
				List<LinkedAction> moduleDependencyActions = [.. prerequisiteActions.Where(x => x.ActionType == ActionType.GatherModuleDependencies)];
				if (moduleDependencyActions.Count > 0)
				{
					ConcurrentDictionary<LinkedAction, bool> preprocessActionToOutdatedFlag = new();
					ActionGraph.GatherAllOutdatedActions(moduleDependencyActions, history, preprocessActionToOutdatedFlag, cppDependencyCache, buildConfiguration.IgnoreOutdatedImportLibraries, logger);

					List<LinkedAction> preprocessActions = [.. preprocessActionToOutdatedFlag.Where(x => x.Value).Select(x => x.Key)];
					if (preprocessActions.Count > 0)
					{
						logger.LogInformation("Updating module dependencies...");
						await ActionGraph.ExecuteActionsAsync(buildConfiguration, preprocessActions, targetDescriptors, logger, null);

						foreach (FileItem producedItem in preprocessActions.SelectMany(x => x.ProducedItems))
						{
							producedItem.ResetCachedInfo();
						}
					}
				}

				// Figure out which actions need to be built
				ConcurrentDictionary<LinkedAction, bool> actionToOutdatedFlag = new();
				for (int targetIdx = 0; targetIdx < targetDescriptors.Count; targetIdx++)
				{
					TargetDescriptor targetDescriptor = targetDescriptors[targetIdx];

					// Update the module dependencies
					Dictionary<string, FileItem> moduleOutputs = new(StringComparer.Ordinal);
					if (moduleDependencyActions.Count > 0)
					{
						Dictionary<FileItem, List<string>> moduleImports = [];

						List<FileItem> compiledModuleInterfaces = [];
						foreach (LinkedAction moduleDependencyAction in moduleDependencyActions)
						{
							ICppCompileAction? cppModulesAction = moduleDependencyAction.Inner as ICppCompileAction;
							if (cppModulesAction != null && cppModulesAction.CompiledModuleInterfaceFile != null)
							{
								string? producedModule;
								if (cppDependencyCache.TryGetProducedModule(moduleDependencyAction.DependencyListFile!, logger, out producedModule))
								{
									moduleOutputs[producedModule] = cppModulesAction.CompiledModuleInterfaceFile;
								}

								List<(string Name, string BMI)>? importedModules;
								if (cppDependencyCache.TryGetImportedModules(moduleDependencyAction.DependencyListFile!, logger, out importedModules))
								{
									moduleImports[cppModulesAction.CompiledModuleInterfaceFile] = [.. importedModules.Select(x => x.Name)];
								}

								compiledModuleInterfaces.Add(cppModulesAction.CompiledModuleInterfaceFile);
							}
						}

						Dictionary<FileItem, string> moduleInputs = moduleOutputs.ToDictionary(x => x.Value, x => x.Key);
						foreach (LinkedAction prerequisiteAction in prerequisiteActions)
						{
							if (prerequisiteAction.ActionType == ActionType.CompileModuleInterface)
							{
								ICppCompileAction cppModulesAction = (ICppCompileAction)prerequisiteAction.Inner;

								List<string>? importedModules;
								if (moduleImports.TryGetValue(cppModulesAction.CompiledModuleInterfaceFile!, out importedModules))
								{
									foreach (string importedModule in importedModules)
									{
										FileItem? moduleOutput;
										if (moduleOutputs.TryGetValue(importedModule, out moduleOutput))
										{
											Action newAction = new(prerequisiteAction.Inner);
											newAction.PrerequisiteItems.Add(moduleOutput);
											newAction.CommandArguments += String.Format(" /reference \"{0}={1}\"", importedModule, moduleOutput.FullName);
											prerequisiteAction.Inner = newAction;
										}
										else
										{
											throw new BuildException("Unable to find interface for module '{0}'", importedModule);
										}
									}
								}
							}
							else if (prerequisiteAction.ActionType == ActionType.Compile)
							{
								foreach (FileItem prerequisiteItem in prerequisiteAction.PrerequisiteItems)
								{
									string? moduleName;
									if (moduleInputs.TryGetValue(prerequisiteItem, out moduleName))
									{
										Action newAction = new(prerequisiteAction.Inner);
										newAction.CommandArguments += String.Format(" /reference \"{0}={1}\"", moduleName, prerequisiteItem.AbsolutePath);
										prerequisiteAction.Inner = newAction;
									}
								}
							}
							else
							{
								if (prerequisiteAction.ActionType != ActionType.GatherModuleDependencies)
								{
									Action newAction = new(prerequisiteAction.Inner);
									newAction.PrerequisiteItems.UnionWith(compiledModuleInterfaces);
									prerequisiteAction.Inner = newAction;
								}
							}
						}
					}

					// Plan the actions to execute for the build. For single file compiles, always rebuild the source file regardless of whether it's out of date.
					ActionGraph.GatherAllOutdatedActions(prerequisiteActions, history, actionToOutdatedFlag, cppDependencyCache, buildConfiguration.IgnoreOutdatedImportLibraries, logger);
				}

				// Link the action graph again to sort it
				List<LinkedAction> mergedActionsToExecute = [.. actionToOutdatedFlag.Where(x => x.Value).Select(x => x.Key)];

				// if we want to only run one type of action, filter it now
				if (actionTypeFilter != null)
				{
					ActionType filter;
					if (Enum.TryParse<ActionType>(actionTypeFilter, out filter))
					{
						mergedActionsToExecute = [.. mergedActionsToExecute.Where(x => x.ActionType == filter)];
					}
					else
					{
						throw new BuildException($"Unknown ActionType for ActionTypeFilter: {actionTypeFilter}");
					}
				}

				ActionGraph.Link(mergedActionsToExecute, logger);

				// Allow hot reload to override the actions
				int hotReloadTargetIdx = -1;
				for (int idx = 0; idx < targetDescriptors.Count; idx++)
				{
					if (targetDescriptors[idx].HotReloadMode != HotReloadMode.Disabled)
					{
						if (hotReloadTargetIdx != -1)
						{
							throw new BuildException("Unable to perform hot reload with multiple targets.");
						}
						else
						{
							mergedActionsToExecute = HotReload.PatchActionsForTarget(buildConfiguration, targetDescriptors[idx], makefiles[idx], prerequisiteActions, mergedActionsToExecute, initialPatchedOldLocationToNewLocation, logger);
						}
						hotReloadTargetIdx = idx;
					}
					else if (mergedActionsToExecute.Count > 0)
					{
						HotReload.CheckForLiveCodingSessionActive(targetDescriptors[idx], makefiles[idx], buildConfiguration, logger);
					}
				}

				if (hotReloadTargetIdx != -1)
				{
					logger.LogDebug("Re-evaluating action graph");
					// Re-check the graph to remove any LiveCoding actions added by PatchActionsForTarget() that are already up to date.
					ConcurrentDictionary<LinkedAction, bool> liveActionToOutdatedFlag = new(Environment.ProcessorCount, mergedActionsToExecute.Count);
					ActionGraph.GatherAllOutdatedActions(mergedActionsToExecute, history, liveActionToOutdatedFlag, cppDependencyCache, buildConfiguration.IgnoreOutdatedImportLibraries, logger);
					List<LinkedAction> liveCodingActionsToExecute = [.. liveActionToOutdatedFlag.Where(x => x.Value).Select(x => x.Key)];
					ActionGraph.Link(liveCodingActionsToExecute, logger);
					mergedActionsToExecute = liveCodingActionsToExecute;
				}

				// Make sure we're not modifying any existing engine files while allowing new engine files to be created
				if (options.HasFlag(BuildOptions.NoEngineChanges))
				{
					IEnumerable<FileItem> engineChanges = mergedActionsToExecute.SelectMany(x => x.ProducedItems).Where(x => x.Location.IsUnderDirectory(Unreal.EngineDirectory) && x.Exists).Distinct().OrderBy(x => x.AbsolutePath);
					if (engineChanges.Any())
					{
						StringBuilder result = new("Building would modify the following existing engine files:");
						result.AppendLine();
						foreach (FileItem engineChange in engineChanges)
						{
							result.AppendLine(engineChange.FullName);
						}
						result.AppendLine();
						result.AppendLine("Please build from an IDE instead.");
						logger.LogError("{Result}", result.ToString());
						throw new CompilationResultException(CompilationResult.FailedDueToEngineChange);
					}
				}

				// Make sure the appropriate executor is selected
				foreach (TargetDescriptor targetDescriptor in targetDescriptors)
				{
					UEBuildPlatform buildPlatform = UEBuildPlatform.GetBuildPlatform(targetDescriptor.Platform);
					buildConfiguration.AllowXGE &= buildPlatform.CanUseXGE();
					buildConfiguration.AllowFASTBuild &= buildPlatform.CanUseFASTBuild();
					buildConfiguration.AllowSNDBS &= buildPlatform.CanUseSNDBS();
				}

				// Delete produced items that are outdated.
				ActionGraph.DeleteOutdatedProducedItems(mergedActionsToExecute, logger);

				// Save all the action histories now that files have been removed. We have to do this after deleting produced items to ensure that any
				// items created during the build don't have the wrong command line.
				using (UbtTracer.StartActiveSpan($"SaveActionHistory"))
				{
					await preloadHistoryTask;
					await history.SaveAsync();
				}

				// Create directories for the outdated produced items.
				ActionGraph.CreateDirectoriesForProducedItems(mergedActionsToExecute);

				actionGraphTimer.End();

				// Execute the actions
				if ((options & BuildOptions.XGEExport) != 0)
				{
					OutputToolchainInfo(targetDescriptors, makefiles, logger);

					// Just export to an XML file
					using (UbtTracer.StartActiveSpan("XGE.ExportActions()"))
					{
						XGE.ExportActions(mergedActionsToExecute, logger);
					}
				}
				else if (writeOutdatedActionsFile != null)
				{
					OutputToolchainInfo(targetDescriptors, makefiles, logger);

					// Write actions to an output file
					using (UbtTracer.StartActiveSpan("ActionGraph.WriteActions"))
					{
						ActionGraph.ExportJson(mergedActionsToExecute, writeOutdatedActionsFile);
						logger.LogInformation("Exported build actions to {WriteOutdatedActionsFile}", writeOutdatedActionsFile);
					}
				}
				else
				{
					// Execute the actions
					if (mergedActionsToExecute.Count != 0)
					{
						if (targetDescriptors.Any(x => !x.Quiet))
						{
							logger.LogInformation("Building {Targets}...", StringUtils.FormatList(targetDescriptors.Select(x => x.Name).Distinct()));
						}

						OutputToolchainInfo(targetDescriptors, makefiles, logger);

						ActionExecutor.SetMemoryPerActionOverride(makefiles.Select(x => x.MemoryPerActionGB).Max());
					}

					//using ITimelineEvent ExcuteTimer = Timeline.ScopeEvent("Executing ActionGraph");
					using (UbtTracer.StartActiveSpan("ActionGraph.ExecuteActions()", initialAttributes: UbaTraceProcessor.HideFromUba))
					{
						await ActionGraph.ExecuteActionsAsync(buildConfiguration, mergedActionsToExecute, targetDescriptors, logger, executor);
					}

					// Log the output binary path for each target
					foreach (TargetMakefile makefile in makefiles)
					{
						logger.LogInformation("Output binary: {ExecutableFile}", makefile.ExecutableFile);
					}

					// these are parsed by external tools wishing to open this file directly
					foreach (LinkedAction buildAction in mergedActionsToExecute.Where(buildAction => buildAction.ActionType == ActionType.Compile && (buildAction.Inner as VCCompileAction)?.IsAnalyzing != true))
					{
						FileItem? preprocessedFile = buildAction.ProducedItems.FirstOrDefault(x => x.HasExtension(".i"));
						if (preprocessedFile != null)
						{
							logger.LogInformation("PreProcessPath: {File}", preprocessedFile);
						}

						FileItem? assemblyPath = buildAction.ProducedItems.FirstOrDefault(x => x.HasExtension(".asm"));
						if (assemblyPath != null)
						{
							logger.LogInformation("AssemblyPath: {File}", assemblyPath);
						}
					}

					// Run the deployment steps
					using TelemetrySpan deployTimer = UbtTracer.StartActiveSpan("Deploying targets");
					foreach (TargetMakefile makefile in makefiles)
					{
						// Receipt file may not exist when compiling specific files
						if (makefile.DeployAfterCompile && FileReference.Exists(makefile.ReceiptFile))
						{
							TargetReceipt receipt = TargetReceipt.Read(makefile.ReceiptFile);
							logger.LogInformation("Deploying {ReceiptTargetName} {ReceiptPlatform} {ReceiptConfiguration}...", receipt.TargetName, receipt.Platform, receipt.Configuration);

							UEBuildPlatform.GetBuildPlatform(receipt.Platform).Deploy(receipt);
						}
					}
				}
			}
			else
			{
				using TelemetrySpan metadataTimer = UbtTracer.StartActiveSpan("Writing Target Metadata");
				foreach (TargetMakefile makefile in makefiles)
				{
					FileReference targetInfoFile = FileReference.Combine(makefile.ProjectIntermediateDirectory, "TargetMetadata.json");
					if (FileReference.Exists(targetInfoFile))
					{
						List<string> argumentsList =
						[
							$"-Input={targetInfoFile}",
							$"-Version={WriteMetadataMode.CurrentVersionNumber}"
						];
						CommandLineArguments arguments = new([.. argumentsList]);
						WriteMetadataMode metadataMode = new();
						await metadataMode.ExecuteAsync(arguments, logger);
					}
				}
			}
		}

		internal static (ImmutableArray<FileItem> ProducedItems, ImmutableArray<LinkedAction> ProducedActions) HandleSpecificFileActions(
			BuildConfiguration buildConfiguration,
			TargetDescriptor targetDescriptor,
			TargetMakefile makefile,
			List<LinkedAction> actions,
			ILogger logger)
		{
			if (targetDescriptor.SpecificFilesToCompile.Count != 0)
			{
				// Filter out SpecificFilesToCompile so only source files and headers included in the target are considered
				HashSet<FileReference> targetFiles = [.. makefile.SourceAndHeaderFiles.Select(x => x.Location)];
				List<FileReference> filesToBuild = [.. targetDescriptor.SpecificFilesToCompile
					.Where(x => targetFiles.Contains(x))];

				// If we have specific files to build we need to put those as MergedOutputItems (and create special single file actions if needed)
				if (filesToBuild.Count != 0)
				{
					// If there are headers in the list, expand the FilesToBuild to also include all files that include those headers
					if (targetDescriptor.SingleFileBuildDependents)
					{
						filesToBuild = GetAllSourceFilesIncludingHeader(filesToBuild, targetDescriptor.ProjectFile, makefile.Actions, logger);
					}

					// We have specific files to compile so we will only queue up those files.
					return CreateLinkedActionsFromFileList(targetDescriptor, buildConfiguration, filesToBuild, actions, logger);
				}
			}

			return ([], []);
		}

		internal static (ImmutableArray<FileItem> ProducedItems, ImmutableArray<LinkedAction> ProducedActions) CreateLinkedActionsFromFileList(
			TargetDescriptor target,
			BuildConfiguration buildConfiguration,
			IReadOnlyList<FileReference> fileList,
			IReadOnlyList<LinkedAction> actions,
			ILogger logger)
		{
			// We have specific files to compile so we will only queue up those files.
			// We will also add them to the MergedOutputItems to make sure they are not skipped
			List<FileItem> producedItems = [];
			List<LinkedAction> producedActions = [];

			// First, find all the SpecificFileActions.
			// These are used to create a custom action for the source file in case it is inside a unity or normally not part of the build (headers for example)
			Dictionary<DirectoryReference, ISpecificFileAction> specificFileActions = [];
			foreach (ISpecificFileAction specificFileAction in actions.Select(x => x.Inner).OfType<ISpecificFileAction>())
			{
				specificFileActions.TryAdd(specificFileAction.RootDirectory, specificFileAction);
			}

			SourceFileMetadataCache metadataCache = SourceFileMetadataCache.CreateHierarchy(null, logger);

			// PVS single-file: accumulate analysis actions and create one gather action after the loop; a per-file gather made them all race to write the shared .single.log.
			LinkedAction? pvsFinalizeAction = actions.FirstOrDefault(x => x.CommandDescription == "Process PVS-Studio Results");
			HashSet<IExternalAction> pvsAnalysisActions = [];

			// Now traverse all specific files and make sure we find or create actions for them.
			foreach (FileItem sourceFile in fileList.Select(x => FileItem.GetItemByFileReference(x)).Where(x => x.Exists))
			{
				if (sourceFile.HasExtension(".h") && metadataCache.GetHeaderUnitType(sourceFile) != HeaderUnitType.Valid)
				{
					continue;
				}

				ISpecificFileAction? specificFileAction = null;

				// Traverse upwards from file directory to try to find a SpecificFileAction.
				DirectoryItem? dir = sourceFile.Directory;
				while (dir != null)
				{
					if (specificFileActions.TryGetValue(dir.Location, out specificFileAction))
					{
						break;
					}
					dir = dir.GetParentDirectoryItem();
				}

				// We found an action to take care of this file.
				if (specificFileAction != null)
				{
					IExternalAction? newAction = specificFileAction.CreateAction(sourceFile, logger);
					if (newAction != null)
					{
						producedActions.Add(new LinkedAction(newAction, target));
						producedItems.AddRange(newAction.ProducedItems);
						continue;
					}
				}

				// There is no special action for this file.. let's look for any actions that has this exact file as input and use that (for example ispc files)
				IEnumerable<LinkedAction> prereqActions = actions.Where(x => x.PrerequisiteItems.Contains(sourceFile));

				if (prereqActions.Any())
				{
					if (pvsFinalizeAction != null)
					{
						prereqActions = prereqActions.Except([pvsFinalizeAction]);
						pvsAnalysisActions.UnionWith(prereqActions);
					}

					producedItems.AddRange(prereqActions.SelectMany(x => x.ProducedItems));
				}
				else if (!buildConfiguration.IgnoreInvalidFiles)
				{
					logger.LogError("ERROR: Failed to find an Action that can be used to build \"{Path}\" (does target use this file?)", sourceFile);
				}
			}

			if (pvsFinalizeAction != null && pvsAnalysisActions.Count > 0)
			{
				IExternalAction? newPvsFinalizeAction = PVSToolChain.SingleFileFinalizeOutput(pvsFinalizeAction, pvsAnalysisActions);
				if (newPvsFinalizeAction != null)
				{
					producedActions.Add(new LinkedAction(newPvsFinalizeAction, target));
					producedItems.AddRange(newPvsFinalizeAction.ProducedItems);
				}
			}

			return ([.. producedItems], [.. producedActions]);
		}

		/// <summary>
		/// If there are headers in the specific list, this function will expand the list to include all files that include those headers
		/// </summary>
		/// <param name="specificFilesToCompile">List of files to compile</param>
		/// <param name="projectFile">Project file if there is one</param>
		/// <param name="actions">Actions to filter out expansion of files</param>
		/// <param name="logger">Logger for output</param>
		internal static List<FileReference> GetAllSourceFilesIncludingHeader(List<FileReference> specificFilesToCompile, FileReference? projectFile, List<IExternalAction> actions, ILogger logger)
		{
			Func<FileReference, bool> isCode = x => IsHeader(x) || x.HasExtension(".cpp") || x.HasExtension(".c");
			IEnumerable<FileReference> specificHeaderFiles = specificFilesToCompile.Where(IsHeader);
			if (!specificHeaderFiles.Any())
			{
				return specificFilesToCompile;
			}

			logger.LogInformation("Building dependency cache for specified headers");
			foreach (FileReference headerFile in specificHeaderFiles)
			{
				logger.LogDebug("  {HeaderFile}", headerFile);
			}

			// TODO: This code below works very similar to the code before this changelist but is not a great solution for figuring out which files to compile.
			// Suggested approach is to:
			// 1. Write out a file with additional include paths per module.
			// 2. Use the special single file actions to figure out if the specific headers are included by the source files using additional include paths
			// 3. Fix so CppIncludeLookup is including headers... Current code does not handle this: A.h <- B.h <- C.cpp... C.cpp is not added.
			// 4. Cache which files unity files include to reduce number of files needed to be read

			List<DirectoryReference> baseDirs = [Unreal.EngineDirectory];
			DirectoryReference cacheDir = Unreal.EngineDirectory;
			if (projectFile != null)
			{
				baseDirs.Add(projectFile.Directory);
				cacheDir = projectFile.Directory;
			}

			// Ignore generated files
			IEnumerable<FileItem> codeFiles = 
				actions
				.SelectMany(x => x.PrerequisiteItems)
				.Distinct()
				.Where(x => isCode(x.Location) && !x.Name.StartsWith(Unity.ModulePrefix, StringComparison.Ordinal) && !x.HasExtension(".gen.cpp"));

			FileReference includeCache = FileReference.Combine(cacheDir, "Intermediate", "HeaderLookup.dat");
			CppIncludeLookup includeLookup = new(includeCache);
			includeLookup.Load();
			includeLookup.Update(baseDirs, codeFiles);
			includeLookup.Save();

			// Find all files that can be part of this build
			IEnumerable<FileReference> usedFiles = codeFiles.Select(x => x.Location);
			IEnumerable<FileReference> foundFiles = includeLookup.FindFiles(specificFilesToCompile.Select(x => x.GetFileName()).Distinct()).Select(x => x.Location);

			// Found files can be a lot (Commandline.h gives 130.000+ files). And we only want to build the ones that are in existing actions
			IEnumerable<FileReference> newFiles = foundFiles.Intersect(usedFiles).Distinct();

			logger.LogInformation("Found {NewFilesCount} source files", newFiles.Count());
			foreach (FileReference newFile in newFiles.Order())
			{
				logger.LogTrace("  {NewFile}", newFile);
			}

			return [.. newFiles.Concat(specificFilesToCompile).Distinct().Order()];
		}

		/// <summary>
		/// Outputs the toolchain used to build each target
		/// </summary>
		/// <param name="targetDescriptors">List of targets being built</param>
		/// <param name="makefiles">Matching array of makefiles for each target</param>
		/// <param name="logger">Logger for output</param>
		static void OutputToolchainInfo(List<TargetDescriptor> targetDescriptors, TargetMakefile[] makefiles, ILogger logger)
		{
			Dictionary<(string, UnrealTargetPlatform, UnrealTargetConfiguration), IEnumerable<string>> distinctTargets = [];
			for (int idx = 0; idx < targetDescriptors.Count; idx++)
			{
				if (!targetDescriptors[idx].Quiet && makefiles[idx].Diagnostics.Count > 0)
				{
					distinctTargets.TryAdd((targetDescriptors[idx].Name, targetDescriptors[idx].Platform, targetDescriptors[idx].Configuration), makefiles[idx].Diagnostics);
				}
			}

			if (distinctTargets.Count == 0)
			{
				return;
			}

			logger.LogInformation("===== Toolchain Information =====");
			if (distinctTargets.Count == 1)
			{
				foreach (string diagnostic in distinctTargets.First().Value)
				{
					logger.LogInformation("{Diagnostic}", diagnostic);
				}
			}
			else
			{
				foreach (KeyValuePair<(string, UnrealTargetPlatform, UnrealTargetConfiguration), IEnumerable<string>> distinctTarget in distinctTargets)
				{
					logger.LogInformation("{Name} {Platform} {Configuration}:", distinctTarget.Key.Item1, distinctTarget.Key.Item2, distinctTarget.Key.Item3);
					foreach (string diagnostic in distinctTarget.Value)
					{
						logger.LogInformation("  {Diagnostic}", diagnostic);
					}
				}
			}
			logger.LogInformation("===== End Toolchain Information =====");
		}

		/// <summary>
		/// Returns true if File is header
		/// </summary>
		/// <param name="file">File to check</param>
		internal static bool IsHeader(FileReference file) { return file.HasExtension(".h") || file.HasExtension(".hpp") || file.HasExtension(".hxx"); }

		/// <summary>
		/// Creates the makefile for a target. If an existing, valid makefile already exists on disk, loads that instead.
		/// </summary>
		/// <param name="buildConfiguration">The build configuration</param>
		/// <param name="targetDescriptor">Target being built</param>
		/// <param name="workingSet">Set of source files which are part of the working set</param>
		/// <param name="logger">Logger for output</param>
		/// <param name="cppDependencyCache">If specified, mounted with the target's own intermediate folder (eg. targets with a unique build environment)</param>
		/// <returns>Makefile for the given target</returns>
		internal static async Task<TargetMakefile> CreateMakefileAsync(BuildConfiguration buildConfiguration, TargetDescriptor targetDescriptor, ISourceFileWorkingSet workingSet, ILogger logger, CppDependencyCache? cppDependencyCache = null)
		{
			await Task.CompletedTask;

			List<Task> tasks = [];
			try
			{
				List<List<(TargetDescriptor, TargetMakefile Makefile)>> targetsPasses = CreateMakefiles(buildConfiguration, [targetDescriptor], workingSet, logger, false, false, tasks, cppDependencyCache, new(false, true));
				return targetsPasses[0][0].Makefile;
			}
			finally
			{
				await Task.WhenAll([.. tasks]);
			}
		}

		// Function that will load makefile and check if it is valid. (First round of targets will have their makefiles loaded in parallel with other work)
		private static (TargetMakefile? makefile, bool ranPrebuildScripts) LoadMakefile(FileReference location, TargetDescriptor descriptor, ISourceFileWorkingSet workingSet, ILogger logger)
		{
			string? reasonNotLoaded;
			TargetMakefile? makefile = TargetMakefile.Load(location, descriptor.ProjectFile, descriptor.Platform, descriptor.AdditionalArguments.GetRawArray(), logger, out reasonNotLoaded);
			if (makefile == null)
			{
				logger.LogInformation("Creating makefile for {DescriptorName} ({ReasonNotLoaded})", descriptor.Name, reasonNotLoaded);
				return (null, false);
			}

			// Execute the scripts.
			Utils.ExecuteCustomBuildSteps(makefile.PreBuildScripts, logger);

			// Check that the makefile is still valid
			string? reason;
			if (!TargetMakefile.IsValidForSourceFiles(makefile, descriptor.ProjectFile, descriptor.Platform, workingSet, logger, out reason))
			{
				logger.LogInformation("Invalidating makefile for {DescriptorName} ({Reason})", descriptor.Name, reason);
				return (null, true);
			}

			return (makefile, true);
		}

		/// <summary>
		/// Restores the environment variables that a makefile saved
		/// </summary>
		/// <param name="environmentVariables">The names and values of the environment variables</param>
		internal static void RestoreEnvironmentVariables(IEnumerable<Tuple<string, string>> environmentVariables)
		{
			foreach (Tuple<string, string> environmentVariable in environmentVariables)
			{
				// Each PGO target adds its own translations, so the restore must keep the ones that the other targets of this run added
				if (String.Equals(environmentVariable.Item1, VCToolChain.PgoPathTranslationVariable, OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal))
				{
					VCToolChain.RestorePgoPathTranslation(environmentVariable.Item2);
				}
				else
				{
					Environment.SetEnvironmentVariable(environmentVariable.Item1, environmentVariable.Item2);
				}
			}
		}

		private static List<List<(TargetDescriptor, TargetMakefile)>> CreateMakefiles(BuildConfiguration buildConfiguration, List<TargetDescriptor> descriptors, ISourceFileWorkingSet workingSet, ILogger logger, bool runInitScripts, bool skipPreBuildTargets, List<Task> outTasks, CppDependencyCache? cppDependencyCache, FileHashCache fileHashCache)
		{
			List<List<(TargetDescriptor descriptor, TargetMakefile makefile)>> outTargetsPasses = [];

			int helperCount = buildConfiguration.ParallelMakefileGeneration ? -1 : 0;

			Dictionary<FileReference, Task<SourceFileMetadataCache>> sourceFileMetadataCaches = [];

			// Mac toolchain unzips frameworks to a folder outside of Intermediate/Build and also write a .sh file. So we need to mount this directory
			if (OperatingSystem.IsMacOS())
			{
				fileHashCache.Mount(DirectoryReference.Combine(Unreal.WritableEngineDirectory, "Intermediate", "UnzippedFrameworks"), logger);
			}

			int prebuildTargetsSanityCounter = 0;

			while (descriptors.Count != 0) // descriptors list will be reallocated for PrebuildTargets. hence the while-loop
			{
				if (prebuildTargetsSanityCounter++ > 20)
				{
					logger.LogError("Error: Prebuild targets has looped 20 times. Is there a prebuild target pointing back to itself somewhere? ({Descriptors})", String.Join(' ', descriptors.Select(d => d.Name)));
					throw new CompilationResultException(CompilationResult.Unknown);
				}

				List<(TargetDescriptor descriptor, TargetMakefile makefile)> outTargets = [];

				int descriptorCount = descriptors.Count;
				bool skipRulesCompile = buildConfiguration.SkipRulesCompile;
				bool forceRulesCompile = buildConfiguration.ForceRulesCompile;
				bool usePrecompiled = buildConfiguration.UsePrecompiled;

				FileReference?[] makefileLocations = new FileReference[descriptorCount];
				UEBuildTarget[] buildTargets = new UEBuildTarget[descriptorCount];
				IReadOnlyList<FileReference>[] manifestFileNames = new IReadOnlyList<FileReference>[descriptorCount];

				// Start loading unique makefiles
				// Note, there are (very) rare instances of this being the wrong makefile
				// and that is when target rules change name of target. so there is a tiny chance we will waste some time loading a makefile that is not being used
				Dictionary<FileReference, Task<(TargetMakefile?, bool)>> preLoadedMakefiles = [];
				if (buildConfiguration.ParallelMakefileGeneration) // Only preload if parallel is enabled to prevent workingSet from being called from multiple threads
				{
					for (int index = 0; index != descriptorCount; ++index)
					{
						TargetDescriptor descriptor = descriptors[index];
						FileReference makefileLocation = TargetMakefile.GetLocation(descriptor.ProjectFile, descriptor.Name, descriptor.Platform, descriptor.Architectures, descriptor.Configuration, descriptor.IntermediateEnvironment);
						if (!preLoadedMakefiles.ContainsKey(makefileLocation))
						{
							preLoadedMakefiles.Add(makefileLocation, Task.Run(() => { return LoadMakefile(makefileLocation, descriptor, workingSet, logger); }));
						}
					}
				}

				// All appnames have unique folders. So if appnames are different we can run them in parallel.
				// The reason we can't run different targets with same appname in parallel is because of codegen (since codegen is not in target folder)
				// LyraEditor, QAGameEditor etc has the same appname (UnrealEditor) but same codegen folder (for engine part at least)
				Dictionary<string, List<int>> appNameTargetGroups = [];

				// Build all rules objects and populate groups. Start loading makefiles
				Parallel2.For(0, descriptorCount, (index) =>
				{
					TargetDescriptor descriptor = descriptors[index];

					// Create task to load source file metadata cache already here, it will be used later on
					if (descriptor.ProjectFile != null)
					{
						lock (sourceFileMetadataCaches)
						{
							if (!sourceFileMetadataCaches.ContainsKey(descriptor.ProjectFile))
							{
								sourceFileMetadataCaches.Add(descriptor.ProjectFile, Task.Run(() => SourceFileMetadataCache.CreateHierarchy(descriptor.ProjectFile, logger)));
							}
						}
					}

					// Compile/load assembly and create target rules
					(TargetRules rules, RulesAssembly assembly) = UEBuildTarget.CreateRulesObject(descriptor, skipRulesCompile, forceRulesCompile, usePrecompiled, descriptor.IntermediateEnvironment, logger);

					// Create the target. Ctor does not do much so we can create it regardless if we are building it or not
					UEBuildTarget buildTarget = new(descriptor, new ReadOnlyTargetRules(rules), assembly);
					buildTargets[index] = buildTarget;

					// Queue up cppdependencies loading
					cppDependencyCache?.MountAsync(descriptor, buildTarget.AppName, buildTarget.IntermediateEnvironment, logger);

					fileHashCache.Mount(descriptor, buildTarget.AppName, buildTarget.IntermediateEnvironment, logger);

					// Modules compiled for this target alone use a folder named after the target
					if (buildTarget.TargetName != buildTarget.AppName)
					{
						cppDependencyCache?.MountAsync(descriptor, buildTarget.TargetName, buildTarget.IntermediateEnvironment, logger);
						fileHashCache.Mount(descriptor, buildTarget.TargetName, buildTarget.IntermediateEnvironment, logger);
					}

					// Add target to proper app name group
					string appName = $"{buildTarget.AppName}_{buildTarget.Platform}";
					lock (appNameTargetGroups)
					{
						if (!appNameTargetGroups.TryGetValue(appName, out List<int>? appNameTarget))
						{
							appNameTarget = [];
							appNameTargetGroups.Add(appName, appNameTarget);
						}

						appNameTarget.Add(index);
					}
				}, helperCount);

				UEBuildTarget.BuildContext?[] buildContexts = new UEBuildTarget.BuildContext?[descriptorCount];
				UEBuildTarget.CodeGenContext?[] codeGenContexts = new UEBuildTarget.CodeGenContext?[descriptorCount];
				TargetMakefile?[] makefiles = new TargetMakefile?[descriptorCount];
				TelemetrySpan?[] targetTimelines = new TelemetrySpan?[descriptorCount];

				// Will be populated with prebuild targets if there are any
				List<TargetDescriptor> newDescriptors = [];

				// Run all appname groups in parallel
				Parallel2.ForEach(appNameTargetGroups, kv =>
				{
					List<int> appNameTargets = kv.Value;
					appNameTargets.Sort(); // To build in same order as registered

					// All targets with same code gen folder but different engine intermediate dir can run in parallel
					// but they need to sync up for when code gen happens (UHT/VNI)

					Dictionary<DirectoryReference, List<int>> intermediateFolderGroups = [];
					int maxTargetsInIntermediateCount = 0;

					for (int i = 0; i != appNameTargets.Count; ++i)
					{
						int index = appNameTargets[i];
						UEBuildTarget buildTarget = buildTargets[index];
						DirectoryReference dir = buildTarget.EngineIntermediateDirectory;
						if (!intermediateFolderGroups.TryGetValue(dir, out List<int>? intermediateFolderGroup))
						{
							intermediateFolderGroup = [];
							intermediateFolderGroups.Add(dir, intermediateFolderGroup);
						}
						intermediateFolderGroup.Add(index);
						maxTargetsInIntermediateCount = Math.Max(maxTargetsInIntermediateCount, intermediateFolderGroup.Count);
					}

					// We need to track save makefile task so we can wait for it in case we need to load it again.
					// TODO: Just reuse previous one. we don't need to save until we are on the last one.
					ConcurrentDictionary<FileReference, Task> lastSaveMakefileTasks = []; // This must be allocated in here because it is iterated when all passes are done

					List<UEBuildTarget.CodeGenContext>? lastContextsForCodeGen = null;

					try
					{
						// Split up in passes. We run one target from each intermediate folder.
						for (int passIt = 0; passIt != maxTargetsInIntermediateCount; ++passIt)
						{
							List<UEBuildTarget.CodeGenContext> contextsForCodeGen = [];

							// Do everyting up to code gen in parallel
							Parallel2.ForEach(intermediateFolderGroups.Values, intermediateFolderGroup =>
							{
								if (passIt >= intermediateFolderGroup.Count)
								{
									return; // This group is done
								}

								int index = intermediateFolderGroup[passIt];
								TargetDescriptor descriptor = descriptors[index];

								if (runInitScripts)
								{
									// Create and execute the init scripts
									FileReference[] initScripts = CreateInitScripts(descriptor);
									if (initScripts.Length > 0)
									{
										Utils.ExecuteCustomBuildSteps(initScripts, logger);
									}
								}

								TargetMakefile? makefile = null;
								bool ranPrebuildScripts = false;

								UEBuildTarget buildTarget = buildTargets[index];
								ReadOnlyTargetRules targetRules = buildTarget.Rules;

								// Calculating real makefile location. it is likely the same as the preload but not if appname is changed in target rules
								FileReference? makefileLocation = TargetMakefile.GetLocation(targetRules.ProjectFile, targetRules.Name, targetRules.Platform, targetRules.Architectures, targetRules.Configuration, buildTarget.IntermediateEnvironment);
								makefileLocations[index] = makefileLocation;

								if (makefileLocation != null)
								{
									Task<(TargetMakefile?, bool)>? makefileTask = null;
									lock (preLoadedMakefiles)
									{
										if (preLoadedMakefiles.TryGetValue(makefileLocation, out makefileTask))
										{
											preLoadedMakefiles.Remove(makefileLocation);
										}
									}
									if (makefileTask != null)
									{
										(makefile, ranPrebuildScripts) = makefileTask.Result;
									}
									else
									{
										// Need to make sure to wait on previous run's makefile
										lastSaveMakefileTasks.TryRemove(makefileLocation, out Task? lastMakefileSave);
										lastMakefileSave?.Wait();
										(makefile, ranPrebuildScripts) = LoadMakefile(makefileLocation, descriptor, workingSet, logger);
									}
								}

								// This span covers all the work for this target descriptor and is ended once that work
								// is done, which is long after this callback returns. Parallel2 runs several callbacks
								// in sequence on the same thread, so the current span has to be restored on the way out
								// or the next target's span would end up nested inside this one.
								using CurrentSpanScope spanScope = CurrentSpanScope.SaveCurrent();
								targetTimelines[index] = UbtTracer.StartActiveSpan($"{descriptor.Name} {descriptor.Platform} {descriptor.Configuration}");

								List<UEBuildTarget.GenerateHeaderFunc> generatedHeaderFuncs = [];

								// If we couldn't load a valid makefile, create a new one
								if (makefile == null)
								{
									CaptureLogger captureLogger = new();
									try
									{
										buildTarget.PreBuildSetup(captureLogger);

										// Create the pre-build scripts
										FileReference[] preBuildScripts = buildTarget.CreatePreBuildScripts();

										// Execute the pre-build scripts
										if (!ranPrebuildScripts)
										{
											Utils.ExecuteCustomBuildSteps(preBuildScripts, captureLogger);
											ranPrebuildScripts = true;
										}

										SourceFileMetadataCache sourceFileMetaDataCache = descriptor.ProjectFile != null
											? sourceFileMetadataCaches[descriptor.ProjectFile].Result
											: SourceFileMetadataCache.CreateHierarchy(null, logger);

										// Build the target
										UEBuildTarget.BuildContext context = buildTarget.BuildMakefile1(buildConfiguration, descriptor, captureLogger, sourceFileMetaDataCache);
										buildContexts[index] = context;

										makefile = context._makefile;

										makefile.PreBuildScripts = preBuildScripts;

										// Write the clean scripts next to the makefile so a clean can run them without loading the makefile
										buildTarget.CreatePreCleanScript();
										buildTarget.CreatePostCleanScript();

										makefile.MemoryPerActionGB = buildTarget.Rules.MemoryPerActionGB;

										// Save the additional command line arguments
										makefile.AdditionalArguments = descriptor.AdditionalArguments.GetRawArray();

										generatedHeaderFuncs = context._generateHeaderFuncs;
										makefile.LogEvents = [.. captureLogger.Events];
									}
									finally
									{
										captureLogger.RenderTo(logger);
									}
								}
								else
								{
									CaptureLogger captureLogger = new();
									captureLogger.Events.AddRange(makefile.LogEvents);
									captureLogger.RenderTo(logger);
								}

								UEBuildTarget.CodeGenContext codeGenContext = new()
								{
									_descriptor = descriptor,
									_makefile = makefile,
									_targetName = buildTarget.TargetName,
									_generateHeaderFuncs = generatedHeaderFuncs,
									_precompile = buildTarget.Rules.bPrecompile,
									_codeGenSpan = targetTimelines[index],
								};

								codeGenContexts[index] = codeGenContext;

								lock (contextsForCodeGen)
								{
									contextsForCodeGen.Add(codeGenContext);
								}
								makefiles[index] = makefile;
							}, helperCount);

							// Make sure to wait for previous pass codegen and timestamp writes
							if (lastContextsForCodeGen != null)
							{
								UEBuildTarget.WaitCodeGen(lastContextsForCodeGen, false);
								Task.WaitAll([.. UEBuildTarget.GetTimestampTasks(lastContextsForCodeGen)]);
							}

							// Sort codegen based on config with Shipping last.
							// Since shipping often has fewer modules, that means previous configs will include later ones
							contextsForCodeGen.SortBy(context => context._descriptor.Configuration);

							// Run codegen for all targets
							UEBuildTarget.RunCodeGen(buildConfiguration, contextsForCodeGen, logger);

							// If precompiling, the manifest must include the exact set of generated files
							// (subsets can cause end-user compilation errors, supersets cause packaging errors).
							// Because of this, we need to wait for UHT to finish and reset the FileItem cache
							// before moving on to makefile generation (which also generates receipts).
							// UHT plugin exporter output can only be found by scanning once UHT is done, so it needs the wait too.
							if (contextsForCodeGen.Any(c => c._precompile || c._makefile.EnabledUhtPlugins?.Length > 0))
							{
								UEBuildTarget.WaitCodeGen(contextsForCodeGen, prefetchAfterReset: true);
							}

							// Go wide again and finish the work
							Parallel2.ForEach(intermediateFolderGroups.Values, intermediateFolderGroup =>
							{
								if (passIt >= intermediateFolderGroup.Count)
								{
									return; // This group is done
								}

								int index = intermediateFolderGroup[passIt];
								TargetDescriptor descriptor = descriptors[index];

								// Keep tracing this target's work under its own span. This callback runs on a different
								// thread than the one that started the span, so it has to be made current again.
								using CurrentSpanScope spanScope = CurrentSpanScope.MakeCurrent(targetTimelines[index]);

								TargetMakefile makefile = makefiles[index]!;
								UEBuildTarget.BuildContext? buildContext = buildContexts[index];
								Task? saveMakefileTask = null;

								if (buildContext != null)
								{
									UEBuildTarget buildTarget = buildTargets[index];
									manifestFileNames[index] = (index == 0) ? buildTarget.Rules.ManifestFileNames : [.. buildTarget.Rules.ManifestFileNames.Select( x => x.ChangeExtension($".{index}.xml") )]; // generate unique names for the manifests for other threads

									buildTarget.BuildMakefile2(workingSet, logger, buildContext, fileHashCache, manifestFileNames[index]);

									// Save the makefile for next time
									FileReference? makefileLocation = makefileLocations[index];
									if (makefileLocation != null)
									{
										// Save the environment variables. Toolchains etc might set environment variables
										// and we want to be able to restore them on runs where makefile is not invalidated.
										// We know they can contain other target's environment variables too which is bad but by-design atm.
										foreach (System.Collections.DictionaryEntry? environmentVariable in Environment.GetEnvironmentVariables())
										{
											// The session belongs to this run, not the makefile
											if (environmentVariable != null && (string)environmentVariable.Value.Key != "UnrealBuildTool_SessionId")
											{
												makefile.EnvironmentVariables.Add(Tuple.Create((string)environmentVariable.Value.Key, (string)environmentVariable.Value.Value!));
											}
										}

										Task saveTask = Task.Run(() =>
										{
											using TelemetrySpan _ = UbtTracer.StartActiveSpan("SavingMakefile");
											makefile.Save(makefileLocation!);
										});
										saveMakefileTask = saveTask;

										if (!lastSaveMakefileTasks.TryAdd(makefileLocation, saveTask))
										{
											throw new Exception("Can't add savemakefile task. This should never fail");
										}
									}
								}
								else
								{
									RestoreEnvironmentVariables(makefile.EnvironmentVariables);
								}

								lock (outTargets)
								{
									outTargets.Add((descriptor, makefile));
								}

								if (!skipPreBuildTargets)
								{
									foreach (TargetInfo preBuildTarget in makefile.PreBuildTargets)
									{
										lock (newDescriptors)
										{
											newDescriptors.Add(TargetDescriptor.FromTargetInfo(preBuildTarget));
										}
									}
								}

								// The target's span can't be ended here. Code gen (UHT/VNI) and the makefile save were
								// started under it and are still running, and ending a span while work is still being
								// traced under it produces child spans that finish after their parent has finished.
								lock (outTasks)
								{
#pragma warning disable CA2025 // The task takes ownership of the span, and is the only thing that disposes it
									outTasks.Add(EndTimelineWhenWorkIsDone(targetTimelines[index], codeGenContexts[index], saveMakefileTask));
#pragma warning restore CA2025
								}
							}, helperCount);

							lastContextsForCodeGen = contextsForCodeGen;
						}
					}
					catch
					{
						// Make sure makefile saves are waited on when exception occurs
						Task.WaitAll([.. lastSaveMakefileTasks.Values]);
						throw;
					}

					// All passes are done.

					if (lastContextsForCodeGen != null)
					{
						List<Task> timestampTasks = UEBuildTarget.GetTimestampTasks(lastContextsForCodeGen);
						UEBuildTarget.WaitCodeGen(lastContextsForCodeGen, true); // We want to prefetch generated dirs since actiongraph will read file info

						lock (outTasks)
						{
							outTasks.AddRange(timestampTasks);
						}
					}

					lock (outTasks)
					{
						outTasks.AddRange(lastSaveMakefileTasks.Values);
					}
				}, helperCount);

				descriptors = newDescriptors;

				outTargetsPasses.Insert(0, outTargets);

				// In the very rare scenario we preload the wrong makefiles we want to make sure to wait for them in case there are prebuildtargets that use them
				foreach (Task<(TargetMakefile?, bool)> task in preLoadedMakefiles.Values)
				{
					task?.Wait();
				}

				// Make sure to finish all tasks if we have prebuild targets
				if (descriptors.Count != 0)
				{
					Task.WaitAll([.. outTasks]);
					outTasks.Clear();
				}

				// Merge the manifest files back together. @todo: could do better
				for (int index = 1; index != descriptorCount; ++index)
				{
					if (manifestFileNames[index] != null && manifestFileNames[index].Count > 0)
					{
						IReadOnlyList<FileReference> targetManifests = buildTargets[index].Rules.ManifestFileNames;
						IReadOnlyList<FileReference> workingSetManifests = manifestFileNames[index];
						if (workingSetManifests.Count != targetManifests.Count)
						{
							throw new BuildException("Manifest count mismatch for {0} ... {1} != {2}", buildTargets[index].TargetName, workingSetManifests.Count, targetManifests.Count);
						}
						for (int manifestIndex = 0; manifestIndex < workingSetManifests.Count; ++manifestIndex)
						{
							FileReference[] sourceManifests = [targetManifests[manifestIndex], workingSetManifests[manifestIndex]];
							UEBuildTarget.CombineManifests( targetManifests[manifestIndex], sourceManifests, logger);
						}
					}
				}
			}

			return outTargetsPasses;
		}

		/// <summary>
		/// Ends the span covering all the work for a target descriptor, once that work has finished. Code gen
		/// (UHT/VNI) and the makefile save are started while the makefile is being created but keep running
		/// after the pass that started them has moved on, and a span has to outlive everything traced under it.
		/// </summary>
		/// <param name="timeline">Span covering all the work for the target descriptor.</param>
		/// <param name="codeGenContext">Code gen context holding the code gen tasks started for the target.</param>
		/// <param name="saveMakefileTask">Task saving the makefile for the target.</param>
		/// <returns>Task that completes once the span has been ended. Must be waited on before the tracer provider is shut down.</returns>
		private static Task EndTimelineWhenWorkIsDone(TelemetrySpan? timeline, UEBuildTarget.CodeGenContext? codeGenContext, Task? saveMakefileTask)
		{
			if (timeline == null)
			{
				return Task.CompletedTask;
			}

			Task?[] work = [codeGenContext?._uhtRun, codeGenContext?._uhtTimestamp, codeGenContext?._vniRun, saveMakefileTask];

			return Task.WhenAll(work.OfType<Task>()).ContinueWith(completedWork =>
			{
				// Whoever waits for the code gen and makefile save tasks reports their failures, this only
				// needs to observe them so they are not reported as unobserved task exceptions as well.
				_ = completedWork.Exception;

				timeline.Dispose();
			}, CancellationToken.None, TaskContinuationOptions.None, TaskScheduler.Default);
		}

		/// <summary>
		/// Determines all the actions that should be executed for a target (filtering for single module/file, etc..)
		/// </summary>
		/// <param name="targetDescriptor">The target being built</param>
		/// <param name="makefile">Makefile for the target</param>
		/// <param name="outputItems">Set of all output items</param>
		/// <returns>List of actions that need to be executed</returns>
		static void GatherOutputItems(TargetDescriptor targetDescriptor, TargetMakefile makefile, HashSet<FileItem> outputItems)
		{
			if (targetDescriptor.SpecificFilesToCompile.Count > 0)
			{
			}
			else if (targetDescriptor.OnlyModuleNames.Count > 0)
			{
				// Find the output items for this module
				foreach (string onlyModuleName in targetDescriptor.OnlyModuleNames)
				{
					FileItem[]? outputItemsForModule;
					if (!makefile.ModuleNameToOutputItems.TryGetValue(onlyModuleName, out outputItemsForModule))
					{
						throw new BuildException("Unable to find output items for module '{0}'", onlyModuleName);
					}
					outputItems.UnionWith(outputItemsForModule);
				}
			}
			else
			{
				// Use all the output items from the target
				outputItems.UnionWith(makefile.OutputItems);
			}
		}

		/// <summary>
		/// Merge action graphs for multiple targets into a single set of actions. Sets group names on merged actions to indicate which target they belong to.
		/// </summary>
		/// <param name="targetDescriptors">List of target descriptors</param>
		/// <param name="targetActions">Array of actions for each target</param>
		/// <returns>List of merged actions</returns>
		static List<LinkedAction> MergeActionGraphs(List<TargetDescriptor> targetDescriptors, List<LinkedAction>[] targetActions)
		{
			// Set of all output items. Knowing that there are no conflicts in produced items, we use this to eliminate duplicate actions.
			Dictionary<FileItem, LinkedAction> outputItemToProducingAction = [];
			HashSet<LinkedAction> ignoreConflictActions = [];
			for (int targetIdx = 0; targetIdx < targetDescriptors.Count; targetIdx++)
			{
				string groupPrefix = String.Format("{0}-{1}-{2}", targetDescriptors[targetIdx].Name, targetDescriptors[targetIdx].Platform, targetDescriptors[targetIdx].Configuration);
				foreach (LinkedAction targetAction in targetActions[targetIdx])
				{
					if (!targetAction.ProducedItems.Any())
					{
						continue;
					}

					if (targetAction.IgnoreConflicts())
					{
						ignoreConflictActions.Add(targetAction);
						targetAction.GroupNames.Add(groupPrefix);
						continue;
					}

					FileItem producedItem = targetAction.ProducedItems.First();

					LinkedAction? existingAction;
					if (!outputItemToProducingAction.TryGetValue(producedItem, out existingAction))
					{
						existingAction = new LinkedAction(targetAction, targetDescriptors[targetIdx]);
						outputItemToProducingAction[producedItem] = existingAction;
					}
					existingAction.GroupNames.Add(groupPrefix);
				}
			}
			List<LinkedAction> results = [.. outputItemToProducingAction.Values, .. ignoreConflictActions];
			return results;
		}

		private static void ProcessCoreDumps(DirectoryReference? saveCrashDumpDirectory, ILogger logger)
		{
			if (saveCrashDumpDirectory == null)
			{
				return;
			}

			if (!OperatingSystem.IsWindows())
			{
				return;
			}

			// set to true to have this code create some files in expected locations to report 
			bool testDumpDetection = false;

			using TelemetrySpan scope = UbtTracer.StartActiveSpan("Processing crash dump files");

			DateTime ubtStartTime = Process.GetCurrentProcess().StartTime;

			List<FileReference> foundCrashDumps = [];

			// examine the contents of %LOCALAPPDATA%\CrashDumps
			string? localAppData = Environment.GetEnvironmentVariable("LOCALAPPDATA");
			if (localAppData != null)
			{
				DirectoryReference crashDumpsDirectory = DirectoryReference.Combine(DirectoryReference.FromString(localAppData)!, "CrashDumps");
				if (DirectoryReference.Exists(crashDumpsDirectory))
				{
					if (testDumpDetection)
					{
						System.IO.File.Create(System.IO.Path.Combine(crashDumpsDirectory.FullName, Guid.NewGuid().ToString() + ".dmp")).Close();
					}

					foreach (FileReference crashDump in DirectoryReference.EnumerateFiles(crashDumpsDirectory))
					{
						if (FileReference.GetLastWriteTime(crashDump) > ubtStartTime)
						{
							logger.LogWarning("Crash dump {CrashDump} was created duing UnrealBuildTool execution", crashDump);
							foundCrashDumps.Add(crashDump);
						}
					}
				}
			}

			// examine the contents of %TMP% (on CI agents, this should not be unreasonably slow as the tmp dir gets cleaned between builds
			string? tmp = Environment.GetEnvironmentVariable("TMP");
			if (tmp != null)
			{
				DirectoryReference tmpDir = DirectoryReference.FromString(tmp)!;

				if (testDumpDetection)
				{
#pragma warning disable CA2000 // Left open on purpose, so that copying it fails
					System.IO.File.Create(System.IO.Path.Combine(tmpDir.FullName, Guid.NewGuid().ToString() + ".dmp")); //.Close(); Intentionally not closed, to trigger catch() block below
#pragma warning restore CA2000
				}

				List<DirectoryReference> accessibleTmpDirectories = [tmpDir];

				for (int i = 0; i < accessibleTmpDirectories.Count; ++i)
				{
					try
					{
						// Manual recursion to avoid the case where an inaccessible file prevents us from iterating reachable parts of the dir
						accessibleTmpDirectories.AddRange(DirectoryReference.EnumerateDirectories(accessibleTmpDirectories[i]));

						foreach (FileReference tmpFile in DirectoryReference.EnumerateFiles(accessibleTmpDirectories[i]))
						{
							if (tmpFile.HasExtension(".dmp") && FileReference.GetLastWriteTime(tmpFile) > ubtStartTime)
							{
								logger.LogWarning("Crash dump {TmpFile} was created duing UnrealBuildTool execution", tmpFile);
								foundCrashDumps.Add(tmpFile);
							}
						}
					}
					catch
					{
						// silently ignore inaccessible directories
					}
				}
			}

			if (foundCrashDumps.Count > 0)
			{
				DirectoryReference.CreateDirectory(saveCrashDumpDirectory);
				foreach (FileReference crashDump in foundCrashDumps)
				{
					logger.LogInformation("Copying {CrashDump} to {SaveCrashDumpDirectory}", crashDump, saveCrashDumpDirectory);
					try
					{
						FileReference.Copy(crashDump, FileReference.Combine(saveCrashDumpDirectory, crashDump.GetFileName()));
					}
					catch (Exception ex)
					{
						// don't stop if there was a problem copying one of the files
						logger.LogWarning("Failed to copy crash dump {CrashDump}: {Ex}", crashDump, ExceptionUtils.FormatException(ex));
					}
				}
			}
		}
	}
}

