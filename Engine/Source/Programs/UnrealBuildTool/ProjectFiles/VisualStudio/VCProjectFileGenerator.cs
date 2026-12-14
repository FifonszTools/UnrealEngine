// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Runtime.Versioning;
using System.Security.Cryptography;
using System.Text;
using EpicGames.Core;
using Microsoft.Build.Construction;
using Microsoft.Extensions.Logging;
using OpenTelemetry.Trace;
using UnrealBuildBase;
using UnrealBuildTool.ProjectFiles.VisualStudio;

namespace UnrealBuildTool
{
	enum VCProjectFileFormat
	{
		Default,          // Default to the best installed version, but allow SDKs to override
		VisualStudio2022,
		VisualStudio2026,
	}

	/// <summary>
	/// How the NMake rebuild and clean command lines of a project configuration relate to its build command line
	/// </summary>
	enum NMakeCommandLineKind
	{
		/// <summary>
		/// The rebuild and clean command lines are written as literals
		/// </summary>
		Literal,

		/// <summary>
		/// Rebuild and clean run the rebuild and clean batch files with the arguments of the build batch file
		/// </summary>
		Standard,

		/// <summary>
		/// Rebuild and clean append -RebuildTests and -CleanTests to the build command line of a test target
		/// </summary>
		Test,
	}

	class VCProjectFileSettings
	{
		/// <summary>
		/// The version of Visual Studio to generate project files for.
		/// </summary>
		[XmlConfigFile(Category = "VCProjectFileGenerator", Name = "Version")]
		public VCProjectFileFormat ProjectFileFormat = VCProjectFileFormat.Default;

		/// <summary>
		/// Puts the most common include paths in the IncludePath property in the MSBuild project. This significantly reduces Visual Studio
		/// memory usage (measured 1.1GB -> 500mb), but seems to be causing issues with Visual Assist. Value here specifies maximum length
		/// of the include path list in KB.
		/// </summary>
		[XmlConfigFile(Category = "VCProjectFileGenerator")]
		public int MaxSharedIncludePaths = 24 * 1024;

		/// <summary>
		/// Whether projects import a shared property sheet that derives the NMake rebuild and clean command lines from the build command line, instead of writing them in each configuration.
		/// </summary>
		public bool ShareNMakeCommandLines { get; set; } = true;

		/// <summary>
		/// Semi-colon separated list of paths that should not be added to the projects include paths. Useful for omitting third-party headers
		/// (e.g ThirdParty/WebRTC) from intellisense suggestions and reducing memory footprints.
		/// </summary>
		[XmlConfigFile(Category = "VCProjectFileGenerator")]
		public string ExcludedIncludePaths = "";

		/// <summary>
		/// Semi-colon separated list of paths that should not be added to the projects. Useful for omitting third-party files
		/// (e.g ThirdParty/WebRTC) from intellisense suggestions and reducing memory footprints.
		/// </summary>
		[XmlConfigFile(Category = "VCProjectFileGenerator")]
		public string ExcludedFilePaths = "";

		/// <summary>
		/// Whether to write a solution option (suo) file for the sln.
		/// </summary>
		[XmlConfigFile(Category = "BuildConfiguration", Name = "bWriteSolutionOptionFile")]
		public bool WriteSolutionOptionFile = true;

		/// <summary>
		/// Whether to write a .vsconfig file next to the sln to suggest components to install.
		/// </summary>
		[XmlConfigFile(Category = "BuildConfiguration", Name = "bVsConfigFile")]
		public bool WriteVsConfigFile = true;

		/// <summary>
		/// Whether to write only the .slnx file, without the .sln file, for the primary, Automation and DotNet solutions in the Visual Studio 2026 format. The Visual Studio 2022 format always writes both.
		/// </summary>
		[XmlConfigFile(Category = "VCProjectFileGenerator", Name = "bWriteOnlySlnxForVisualStudio2026")]
		[CommandLine("-SlnxOnly")]
		public bool WriteOnlySlnxForVisualStudio2026 = false;

		/// <summary>
		/// Whether to create the IntelliSense environments of every default IntelliSense configuration of the targets of each project.
		/// </summary>
		[XmlConfigFile(Category = "VCProjectFileGenerator", Name = "bPerConfigurationIntelliSense")]
		[CommandLine("-PerConfigurationIntelliSense")]
		public bool PerConfigurationIntelliSense = false;

		/// <summary>
		/// Forces UBT to be built in debug configuration, regardless of the solution configuration
		/// </summary>
		[XmlConfigFile(Category = "VCProjectFileGenerator", Name = "bBuildUBTInDebug")]
		public bool BuildUBTInDebug = false;

		/// <summary>
		/// Whether to add the -FastPDB option to build command lines by default.
		/// </summary>
		[XmlConfigFile(Category = "BuildConfiguration", Name = "bAddFastPDBToProjects")]
		public bool AddFastPDBToProjects = false;

		/// <summary>
		/// Whether to generate per-file intellisense data.
		/// </summary>
		[XmlConfigFile(Category = "BuildConfiguration", Name = "bUsePerFileIntellisense")]
		public bool UsePerFileIntellisense = true;

		/// <summary>
		/// Whether to treat headers as ClCompile. May cause intellisense issues but allows the VS Compile command to build headers.
		/// </summary>
		[XmlConfigFile(Category = "VCProjectFileGenerator", Name = "bHeadersAsClCompile")]
		public bool HeadersAsClCompile = false;

		/// <summary>
		/// Whether to include a dependency on ShaderCompileWorker when generating project files for the editor.
		/// </summary>
		[XmlConfigFile(Category = "BuildConfiguration", Name = "bEditorDependsOnShaderCompileWorker")]
		public bool EditorDependsOnShaderCompileWorker = true;

		/// <summary>
		/// Whether to include a dependency on LiveCodingConsole when building targets that support live coding.
		/// </summary>
		[XmlConfigFile(Category = "VCProjectFileGenerator", Name = "bBuildLiveCodingConsole")]
		public bool BuildLiveCodingConsole = false;

		/// <summary>
		/// Whether to generate a project file for each individual target, and not include e.g. Editor/Client/Server in the Configuration.
		/// </summary>
		[XmlConfigFile(Category = "VCProjectFileGenerator", Name = "bMakeProjectPerTarget")]
		public bool MakeProjectPerTarget = false;
	}

	/// <summary>
	/// Visual C++ project file generator implementation
	/// </summary>
	class VCProjectFileGenerator : ProjectFileGenerator
	{
		/// <summary>
		/// The settings object
		/// </summary>
		protected VCProjectFileSettings Settings = new();

		/// <summary>
		/// Set to true to enable a project for each target, and do not put the target type into the configuration
		/// </summary>
		protected override bool MakeProjectPerTarget => Settings.MakeProjectPerTarget;

		/// <summary>
		/// Override for the build tool to use in generated projects. If the compiler version is specified on the command line, we use the same argument on the 
		/// command line for generated projects.
		/// </summary>
		readonly string? _buildToolOverride;

		/// <summary>
		/// Creates the IntelliSense requests of the default configurations and keeps what they read
		/// </summary>
		private readonly VCIntelliSenseCombinationStore _intelliSenseCombinationStore = new();

		/// <summary>
		/// The IntelliSense combinations of the last IntelliSense pass, in request order
		/// </summary>
		internal IReadOnlyList<VCIntelliSenseCombination> IntelliSenseCombinations => _intelliSenseCombinationStore.Combinations;

		/// <summary>
		/// Default constructor
		/// </summary>
		/// <param name="inOnlyGameProject">The single project to generate project files for, or null</param>
		/// <param name="csharpProjCache">A cache for C# projects to prevent needing to parse projects multiple times</param>
		/// <param name="inProjectFileFormat">Override the project file format to use</param>
		/// <param name="inArguments">Additional command line arguments</param>
		public VCProjectFileGenerator(
			FileReference? inOnlyGameProject,
			CSharpProjectCache csharpProjCache,
			VCProjectFileFormat inProjectFileFormat,
			CommandLineArguments inArguments)
			: base(inOnlyGameProject, csharpProjCache)
		{
			XmlConfig.ApplyTo(Settings);
			inArguments.ApplyTo(Settings);

			if (inProjectFileFormat != VCProjectFileFormat.Default)
			{
				Settings.ProjectFileFormat = inProjectFileFormat;
			}

			if (inArguments.HasOption("-2022"))
			{
				_buildToolOverride = "-2022";
			}

			if (inArguments.HasOption("-2026"))
			{
				_buildToolOverride = "-2026";
			}

			// Allow generating the solution even if the only installed toolchain is banned.			
			MicrosoftPlatformSDK.IgnoreToolchainErrors = true;
		}

		public override string[] GetTargetArguments(string[] arguments)
		{
			return [.. arguments.Where(s => String.Equals(s, _buildToolOverride, StringComparison.OrdinalIgnoreCase))];
		}

		/// <inheritdoc/>
		protected override IReadOnlyList<IntelliSenseCombinationRequest> GetIntelliSenseCombinationRequests(IReadOnlyList<(ProjectFile ProjectFile, ProjectTarget Target)> targets, IReadOnlyList<string> arguments, ProjectGenerationContext generationContext, ILogger logger)
		{
			return _intelliSenseCombinationStore.CreateRequests(Settings.PerConfigurationIntelliSense, targets, SupportedConfigurations, GetIntelliSensePlatforms(), arguments, UsePrecompiled, generationContext, logger);
		}

		/// File extension for project files we'll be generating (e.g. ".vcxproj")
		public override string ProjectFileExtension => ".vcxproj";

		/// <summary>
		/// </summary>
		public override void CleanProjectFiles(DirectoryReference inPrimaryProjectDirectory, string inPrimaryProjectName, DirectoryReference inIntermediateProjectFilesDirectory, ILogger logger)
		{
			FileReference primaryProjectFile = FileReference.Combine(inPrimaryProjectDirectory, inPrimaryProjectName);
			FileReference primaryProjDeleteFilename = primaryProjectFile + ".sln";
			if (FileReference.Exists(primaryProjDeleteFilename))
			{
				FileReference.Delete(primaryProjDeleteFilename);
			}
			primaryProjDeleteFilename = primaryProjectFile + ".slnx";
			if (FileReference.Exists(primaryProjDeleteFilename))
			{
				FileReference.Delete(primaryProjDeleteFilename);
			}
			primaryProjDeleteFilename = primaryProjectFile + ".sdf";
			if (FileReference.Exists(primaryProjDeleteFilename))
			{
				FileReference.Delete(primaryProjDeleteFilename);
			}
			primaryProjDeleteFilename = primaryProjectFile + ".suo";
			if (FileReference.Exists(primaryProjDeleteFilename))
			{
				FileReference.Delete(primaryProjDeleteFilename);
			}
			primaryProjDeleteFilename = primaryProjectFile + ".v11.suo";
			if (FileReference.Exists(primaryProjDeleteFilename))
			{
				FileReference.Delete(primaryProjDeleteFilename);
			}
			primaryProjDeleteFilename = primaryProjectFile + ".v12.suo";
			if (FileReference.Exists(primaryProjDeleteFilename))
			{
				FileReference.Delete(primaryProjDeleteFilename);
			}
			primaryProjDeleteFilename = FileReference.Combine(inPrimaryProjectDirectory, ".vsconfig");
			if (FileReference.Exists(primaryProjDeleteFilename))
			{
				FileReference.Delete(primaryProjDeleteFilename);
			}
			FileReference[] dotNetSolutionFiles =
			[
				FileReference.Combine(inPrimaryProjectDirectory, $"DotNet_{inPrimaryProjectName}.sln"),
				FileReference.Combine(inPrimaryProjectDirectory, $"DotNet_{inPrimaryProjectName}.slnx"),
				FileReference.Combine(inPrimaryProjectDirectory, $"Automation_{inPrimaryProjectName}.sln"),
				FileReference.Combine(inPrimaryProjectDirectory, $"Automation_{inPrimaryProjectName}.slnx"),
			];
			foreach (FileReference dotNetSolutionFile in dotNetSolutionFiles)
			{
				if (FileReference.Exists(dotNetSolutionFile))
				{
					FileReference.Delete(dotNetSolutionFile);
				}
			}

			// Delete the project files folder
			DeleteProjectFilesDirectory(inIntermediateProjectFilesDirectory, logger);

			// With -Platforms, the names already end in the platforms, and the outputs of runs with other platforms are left alone
			if (!IsPlatformSuffixApplied)
			{
				DeletePlatformSuffixedProjectFiles(inPrimaryProjectDirectory, inPrimaryProjectName, inIntermediateProjectFilesDirectory, UnrealTargetPlatform.GetValidPlatformNames(), logger);
			}
		}

		/// <summary>
		/// Deletes the solutions that runs with -Platforms wrote, whose names end in their platform names, such as UE_Win64.sln, and the project file folders of those solutions, such as ProjectFilesWin64
		/// </summary>
		/// <param name="primaryProjectDirectory">Directory of the primary project</param>
		/// <param name="primaryProjectName">Name of the primary project</param>
		/// <param name="intermediateProjectFilesDirectory">Intermediate project files folder</param>
		/// <param name="platformNames">Names of the valid platforms</param>
		/// <param name="logger">Logger for output</param>
		internal static void DeletePlatformSuffixedProjectFiles(DirectoryReference primaryProjectDirectory, string primaryProjectName, DirectoryReference intermediateProjectFilesDirectory, IReadOnlyCollection<string> platformNames, ILogger logger)
		{
			HashSet<string> deletedSuffixes = new(StringComparer.OrdinalIgnoreCase);
			if (DirectoryReference.Exists(primaryProjectDirectory))
			{
				string[] solutionPrefixes = [$"{primaryProjectName}_", $"DotNet_{primaryProjectName}_", $"Automation_{primaryProjectName}_"];
				foreach (FileReference solutionFile in DirectoryReference.EnumerateFiles(primaryProjectDirectory).Where(x => x.HasExtension(".sln") || x.HasExtension(".slnx")))
				{
					string fileName = solutionFile.GetFileNameWithoutExtension();
					string? solutionPrefix = solutionPrefixes.FirstOrDefault(x => HasPlatformSuffix(fileName, x, platformNames));
					if (solutionPrefix != null)
					{
						FileReference.Delete(solutionFile);
						deletedSuffixes.Add(fileName[solutionPrefix.Length..]);
					}
				}
			}

			// Other generators' runs with -Platforms use the same folder names, so only the folders of the deleted solutions go
			DirectoryReference? intermediateDirectory = intermediateProjectFilesDirectory.ParentDirectory;
			if (intermediateDirectory != null)
			{
				foreach (string suffix in deletedSuffixes)
				{
					DeleteProjectFilesDirectory(DirectoryReference.Combine(intermediateDirectory, intermediateProjectFilesDirectory.GetDirectoryName() + suffix), logger);
				}
			}
		}

		/// <summary>
		/// Checks whether a name is a prefix followed by platform names in the sorted order that -Platforms writes them, such as UE_LinuxWin64 for the prefix UE_
		/// </summary>
		/// <param name="name">Name to check</param>
		/// <param name="prefix">Prefix before the platform names</param>
		/// <param name="platformNames">Names of the valid platforms</param>
		/// <returns>True if the rest of the name after the prefix is one or more platform names, each sorting after the one before it</returns>
		internal static bool HasPlatformSuffix(string name, string prefix, IReadOnlyCollection<string> platformNames)
		{
			if (name.Length <= prefix.Length || !name.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
			{
				return false;
			}

			// lastPlatforms[i] holds the last platform name of every sorted split of the characters from the end of the prefix to i, so Linux and LinuxArm64 both work
			List<string>?[] lastPlatforms = new List<string>?[name.Length + 1];
			lastPlatforms[prefix.Length] = [];
			for (int end = prefix.Length + 1; end <= name.Length; end++)
			{
				foreach (string platformName in platformNames)
				{
					int start = end - platformName.Length;
					if (start >= prefix.Length
						&& lastPlatforms[start] is List<string> previousPlatforms
						&& String.Compare(name, start, platformName, 0, platformName.Length, StringComparison.OrdinalIgnoreCase) == 0
						&& (start == prefix.Length || previousPlatforms.Any(x => Comparer<string>.Default.Compare(x, platformName) < 0)))
					{
						(lastPlatforms[end] ??= []).Add(platformName);
					}
				}
			}
			return lastPlatforms[name.Length] != null;
		}

		/// <summary>
		/// Deletes a project files folder, ignoring errors
		/// </summary>
		/// <param name="projectFilesDirectory">Folder to delete</param>
		/// <param name="logger">Logger for output</param>
		private static void DeleteProjectFilesDirectory(DirectoryReference projectFilesDirectory, ILogger logger)
		{
			if (DirectoryReference.Exists(projectFilesDirectory))
			{
				try
				{
					DirectoryReference.Delete(projectFilesDirectory, true);
				}
				catch (Exception ex)
				{
					logger.LogInformation("Error while trying to clean project files path {ProjectFilesDirectory}. Ignored.", projectFilesDirectory);
					logger.LogInformation("\t{Message}", ex.Message);
				}
			}
		}

		/// <summary>
		/// Allocates a generator-specific project file object
		/// </summary>
		/// <param name="initFilePath">Path to the project file</param>
		/// <param name="baseDir">The base directory for files within this project</param>
		/// <returns>The newly allocated project file object</returns>
		protected override ProjectFile AllocateProjectFile(FileReference initFilePath, DirectoryReference baseDir)
		{
			return new VCProjectFile(initFilePath, baseDir, Settings.ProjectFileFormat, UsePrecompiled, MakeProjectPerTarget, _buildToolOverride, Settings, false);
		}

		/// "4.0", "12.0", or "14.0", etc...
		public static string GetProjectFileToolVersionString(VCProjectFileFormat projectFileFormat)
		{
			return projectFileFormat switch
			{
				VCProjectFileFormat.VisualStudio2022 => "17.0",
				VCProjectFileFormat.VisualStudio2026 => "18.0",
				_ => String.Empty,
			};
		}

		/// for instance: <PlatformToolset>v110</PlatformToolset>
		public static string GetProjectFilePlatformToolsetVersionString(VCProjectFileFormat projectFileFormat)
		{
			return projectFileFormat switch
			{
				VCProjectFileFormat.VisualStudio2022 => "v143",
				VCProjectFileFormat.VisualStudio2026 => "v145",
				_ => String.Empty,
			};
		}

		public static WindowsCompiler GetCompilerForIntellisense(VCProjectFileFormat projectFileFormat)
		{
			return projectFileFormat switch
			{
				VCProjectFileFormat.VisualStudio2022 => WindowsCompiler.VisualStudio2022,
				VCProjectFileFormat.VisualStudio2026 => WindowsCompiler.VisualStudio2026,
				_ => WindowsCompiler.VisualStudio2022,
			};
		}

		public static void AppendPlatformToolsetProperty(StringBuilder vcProjectFileContent, VCProjectFileFormat projectFileFormat)
		{
			string platformToolsetVersionString = GetProjectFilePlatformToolsetVersionString(projectFileFormat);
			vcProjectFileContent.AppendLine("    <PlatformToolset>{0}</PlatformToolset>", platformToolsetVersionString);
		}

		// parses project ini for Android to get architecture(s) enabled
		public static UnrealArchitectures GetAndroidProjectArchitectures(FileReference? projectFile)
		{
			List<string> activeArches = [];

			// look in ini settings for what platforms to compile for
			ConfigHierarchy ini = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, DirectoryReference.FromFile(projectFile), UnrealTargetPlatform.Android);
			bool build;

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
				activeArches.Add("arm64");
			}

			return new UnrealArchitectures(activeArches);
		}

		/// <summary>
		/// Returns a list of architectures to generate unique VS platforms for.
		/// </summary>
		public static UnrealArchitectures? GetPlatformArchitecturesToGenerate(UEBuildPlatform buildPlatform, ProjectTarget inProjectTarget)
		{
			if (buildPlatform.ArchitectureConfig.Mode == UnrealArchitectureMode.SingleTargetLinkSeparately)
			{
				// this should only be Android at the moment
				if (buildPlatform.Platform == UnrealTargetPlatform.Android)
				{
					return inProjectTarget.UnrealProjectFilePath == null ? buildPlatform.ArchitectureConfig.AllSupportedArchitectures
						: GetAndroidProjectArchitectures(inProjectTarget.UnrealProjectFilePath);
				}
				return buildPlatform.ArchitectureConfig.AllSupportedArchitectures;
			}
			return (buildPlatform.ArchitectureConfig.Mode == UnrealArchitectureMode.OneTargetPerArchitecture) ?
				buildPlatform.ArchitectureConfig.AllSupportedArchitectures : null;
		}

		/// <inheritdoc/>
		protected override void ConfigureProjectFileGeneration(string[] arguments, ref bool includeAllPlatforms, ILogger logger)
		{
			// Call parent implementation first
			base.ConfigureProjectFileGeneration(arguments, ref includeAllPlatforms, logger);
		}

		/// <summary>
		/// Selects which platforms and build configurations we want in the project file
		/// </summary>
		/// <param name="includeAllPlatforms">True if we should include ALL platforms that are supported on this machine.  Otherwise, only desktop platforms will be included.</param>
		/// <param name="logger"></param>
		/// <param name="supportedPlatformNames">Output string for supported platforms, returned as comma-separated values.</param>
		protected override void SetupSupportedPlatformsAndConfigurations(bool includeAllPlatforms, ILogger logger, out string supportedPlatformNames)
		{
			// Call parent implementation to figure out the actual platforms
			base.SetupSupportedPlatformsAndConfigurations(includeAllPlatforms, logger, out supportedPlatformNames);

			// If we have a non-default setting for visual studio, check the compiler exists. If not, revert to the default.
			if (Settings.ProjectFileFormat == VCProjectFileFormat.VisualStudio2022)
			{
				if (!WindowsPlatform.HasCompiler(WindowsCompiler.VisualStudio2022, UnrealArch.X64, logger))
				{
					logger.LogWarning("Visual Studio C++ 2022 installation not found - ignoring preferred project file format.");
					Settings.ProjectFileFormat = VCProjectFileFormat.Default;
				}
			}
			else if (Settings.ProjectFileFormat == VCProjectFileFormat.VisualStudio2026)
			{
				if (!WindowsPlatform.HasCompiler(WindowsCompiler.VisualStudio2026, UnrealArch.X64, logger))
				{
					logger.LogWarning("Visual Studio C++ 2026 installation not found - ignoring preferred project file format.");
					Settings.ProjectFileFormat = VCProjectFileFormat.Default;
				}
			}

			// Certain platforms override the project file format because their debugger add-ins may not yet support the latest
			// version of Visual Studio.  This is their chance to override that.
			// ...but only if the user didn't override this via the command-line.
			if (Settings.ProjectFileFormat == VCProjectFileFormat.Default)
			{
				// Enumerate all the valid installations. This list is already sorted by preference.
				IEnumerable<VisualStudioInstallation> installations = MicrosoftPlatformSDK.FindVisualStudioInstallations(logger)
					.Where(x => WindowsPlatform.HasCompiler(x.Compiler, UnrealArch.X64, logger));

				// Get the corresponding project file format, defaulted to 2026 if none are found
				VCProjectFileFormat format = VCProjectFileFormat.VisualStudio2026;
				foreach (VisualStudioInstallation installation in installations)
				{
					if (installation.Compiler == WindowsCompiler.VisualStudio2022)
					{
						format = VCProjectFileFormat.VisualStudio2022;
						break;
					}
					else if (installation.Compiler == WindowsCompiler.VisualStudio2026)
					{
						format = VCProjectFileFormat.VisualStudio2026;
						break;
					}
				}
				Settings.ProjectFileFormat = format;

				bool downgradeAvailable = installations.Any(x => x.Compiler == WindowsCompiler.VisualStudio2022);

				// Allow the SDKs to override
				foreach (UnrealTargetPlatform supportedPlatform in SupportedPlatforms)
				{
					UEBuildPlatform? buildPlatform;
					if (UEBuildPlatform.TryGetBuildPlatform(supportedPlatform, out buildPlatform))
					{
						// Don't worry about platforms that we're missing SDKs for
						if (buildPlatform.HasRequiredSDKsInstalled() == SDKStatus.Valid)
						{
							VCProjectFileFormat proposedFormat = buildPlatform.GetRequiredVisualStudioVersion();

							if (proposedFormat != VCProjectFileFormat.Default)
							{
								// Reduce the Visual Studio version to the max supported by each platform we plan to include.
								if (Settings.ProjectFileFormat == VCProjectFileFormat.Default || proposedFormat < Settings.ProjectFileFormat)
								{
									logger.LogInformation("Available {SupportedPlatform} SDK does not support Visual Studio 2026.", supportedPlatform);
									Version version = buildPlatform.GetVersionRequiredForVisualStudio(VCProjectFileFormat.VisualStudio2026);
									if (version > new Version())
									{
										logger.LogInformation("Please update {SupportedPlatform} SDK to {Version} if Visual Studio 2026 support is desired.", supportedPlatform, version);
									}
									if (!downgradeAvailable)
									{
										logger.LogInformation("Generated solution cannot be downgraded as no prior Visual Studio version is installed. Please install the prior version of Visual Studio if {SupportedPlatform} SDK support is required.", supportedPlatform);
									}
									else
									{
										logger.LogInformation("Downgrading generated solution to {ProposedFormat}.", proposedFormat);
										logger.LogInformation("To force {ProjectFileFormat} solutions to always be generated add the following to BuildConfiguration.xml:", Settings.ProjectFileFormat);
										logger.LogInformation("  <VCProjectFileGenerator>\r\n    <Version>{ProposedFormat}</Version>\r\n  </VCProjectFileGenerator>", Settings.ProjectFileFormat);
										Settings.ProjectFileFormat = proposedFormat;
									}
									logger.LogInformation("");
								}
							}
						}
					}
				}
			}

			if (IncludeDotNetPrograms && Settings.ProjectFileFormat == VCProjectFileFormat.VisualStudio2022)
			{
#if NET10_0_OR_GREATER
				logger.LogInformation("Visual Studio 2022 does not support .NET 10.0 C# projects, these projects will not be added to the generated solution.");
				logger.LogInformation("Please generate the Visual Studio 2026 solution if .NET 10.0 C# project support is required.");
				IncludeDotNetPrograms = false;
#else
				if (System.Environment.Version.Major >= 10)
				{
					logger.LogInformation("Visual Studio 2022 does not support .NET 10.0 C# projects, these projects will not be added to the generated solution as the current dotnet runtime version is '{Version}'. Compiling with an older dotnet SDK from Visual Studio can cause errors.", System.Runtime.InteropServices.RuntimeInformation.FrameworkDescription);
					logger.LogInformation("Please generate the Visual Studio 2026 solution if .NET 10.0 C# project support is required.");
					IncludeDotNetPrograms = false;
				}
#endif
			}
		}

		/// <summary>
		/// Whether to write a .sln file next to the .slnx file.
		/// </summary>
		/// <param name="projectFileFormat">The project file format being generated</param>
		/// <param name="writeOnlySlnxForVisualStudio2026">Whether only the .slnx is requested for the Visual Studio 2026 format</param>
		/// <returns>True to write the .sln file</returns>
		public static bool ShouldWriteSln(VCProjectFileFormat projectFileFormat, bool writeOnlySlnxForVisualStudio2026)
		{
			// Formats before Visual Studio 2026 always get the .sln, since UBT cannot tell which Visual Studio 2022 versions open .slnx files.
			return projectFileFormat < VCProjectFileFormat.VisualStudio2026 || !writeOnlySlnxForVisualStudio2026;
		}

		/// <summary>
		/// Writes the .sln and the .slnx of a solution, or only the .slnx after deleting a stale .sln.
		/// </summary>
		/// <param name="slnFilePath">Path of the .sln file. The .slnx file has the same path with the .slnx extension.</param>
		/// <param name="writeSln">Whether to write the .sln next to the .slnx. If false, a stale .sln at the same path is deleted.</param>
		/// <param name="buildSolution">Builds the text of the solution. Its argument is true for the .slnx and false for the .sln.</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>True if the solution files were written</returns>
		internal static bool WriteSolutionFiles(FileReference slnFilePath, bool writeSln, Func<bool, string> buildSolution, ILogger logger)
		{
			FileReference slnxFilePath = slnFilePath.ChangeExtension(".slnx");
			if (!writeSln)
			{
				DeleteStaleGeneratedFile(slnFilePath, logger);
				string onlySlnxContents = buildSolution(true);
				logger.LogInformation("Writing '{SolutionPath}'...", slnxFilePath);
				return WriteFileIfChanged(slnxFilePath.FullName, onlySlnxContents, logger);
			}

			Task<string> slnxTask = Task.Run(() => buildSolution(true));
			bool success;
			try
			{
				string slnContents = buildSolution(false);
				logger.LogInformation("Writing '{SolutionPath}'...", slnFilePath);
				success = WriteFileIfChanged(slnFilePath.FullName, slnContents, logger);
			}
			catch
			{
				// The .slnx build must finish before this method throws.
				((Task)slnxTask).ConfigureAwait(ConfigureAwaitOptions.SuppressThrowing).GetAwaiter().GetResult();
				throw;
			}

			string slnxContents = slnxTask.GetAwaiter().GetResult();
			logger.LogInformation("Writing '{SolutionPath}'...", slnxFilePath);
			success &= WriteFileIfChanged(slnxFilePath.FullName, slnxContents, logger);
			return success;
		}

		protected override void GenerateAutomationProjectFiles(
			List<FileReference> allGameProjects,
			PlatformProjectGeneratorCollection platformProjectGenerators,
			ILogger logger)
		{
			string solutionName = $"Automation_{PrimaryProjectName}";
			if (!CanWriteDotNetSolution(solutionName, logger))
			{
				return;
			}

			// We expect this to be called as part of a call that also writes a C++ solution too, so we have to make sure to put
			// this property back to its original value when done.
			PrimaryProjectFolder originalRootFolder = RootFolder;
			List<ProjectFile> originalAutomationProjectFiles = [.. AutomationProjectFiles];
			List<ProjectFile> originalUbtPluginProjectFiles = [.. UbtPluginProjectFiles];
			List<ProjectFile> originalOtherProjectFiles = [.. OtherProjectFiles];

			try
			{
				RootFolder = new(this, "<Root>");
				AutomationProjectFiles.Clear();
				UbtPluginProjectFiles.Clear();
				OtherProjectFiles.Clear();

				AddAutomationProjects(allGameProjects, logger);

				using (UbtTracer.StartActiveSpan("Writing automation project files"))
				{
					_ = WriteDotNetSolution(solutionName, RootFolder, ShouldWriteSln(Settings.ProjectFileFormat, Settings.WriteOnlySlnxForVisualStudio2026), static _ => false, logger);
				}
			}
			finally
			{
				RootFolder = originalRootFolder;
				AutomationProjectFiles.Clear();
				AutomationProjectFiles.AddRange(originalAutomationProjectFiles);
				UbtPluginProjectFiles.Clear();
				UbtPluginProjectFiles.AddRange(originalUbtPluginProjectFiles);
				OtherProjectFiles.Clear();
				OtherProjectFiles.AddRange(originalOtherProjectFiles);
				AllProjectFilesModified = true;
			}
		}

		/// <summary>
		/// Returns whether a solution of C# projects can be generated for the current project file format.
		/// </summary>
		/// <param name="solutionName">Solution name, without extension</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>True if the solution should be written</returns>
		private bool CanWriteDotNetSolution(string solutionName, ILogger logger)
		{
			if (Settings.ProjectFileFormat == VCProjectFileFormat.VisualStudio2022)
			{
				logger.LogInformation(
					"Visual Studio 2022 does not support .NET 10.0 C# projects, and the current dotnet runtime version is '{Version}'. Compiling with an older dotnet SDK from Visual Studio can cause errors.",
					System.Runtime.InteropServices.RuntimeInformation.FrameworkDescription);

				// Some users can't use VS2026 yet (certain platforms are VS2022 only) so we should accomodate for them by generating the C# solutions for 2026 if available.
				if (WindowsPlatform.HasCompiler(WindowsCompiler.VisualStudio2026, UnrealArch.X64, logger))
				{
					logger.LogInformation("The {SolutionName} solution will be generated for Visual Studio 2026.", solutionName);
				}
				else
				{
					logger.LogInformation("The {SolutionName} solution will not be generated.", solutionName);
					return false;
				}
			}
			return true;
		}

		/// <summary>
		/// Writes a solution of C# projects with one "Any CPU" solution configuration per project configuration, and its solution options file.
		/// </summary>
		/// <param name="solutionName">Solution name, without extension</param>
		/// <param name="rootFolder">Root folder of the solution. Every project under it must be a C# project.</param>
		/// <param name="writeSln">Whether to write the .sln next to the .slnx. If false, a stale .sln at the same path is deleted.</param>
		/// <param name="debugPredicate">Returns true for projects that build in Debug under every solution configuration</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>True if the solution files were written</returns>
		private bool WriteDotNetSolution(string solutionName, PrimaryProjectFolder rootFolder, bool writeSln, Predicate<MSBuildProjectFile> debugPredicate, ILogger logger)
		{
			// All projects must be C# here - if they're not, this is a bug and should be fixed.
			IEnumerable<VCSharpProjectFile> csharpProjects = rootFolder.EnumerateAllDescendantProjects().Cast<VCSharpProjectFile>();
			List<string> solutionConfigurations =
			[.. csharpProjects
				.SelectMany(x => x.Configurations)
				.Distinct(StringComparer.OrdinalIgnoreCase)
				// VS will order the solution configurations alphabetically
				.OrderBy(x => x, StringComparer.OrdinalIgnoreCase)
			];
			List<VisualStudioSolutionProjectParams> solutionCombinations =
			[..
				solutionConfigurations.Select(x => new VisualStudioSolutionProjectParams(x, "Any CPU"))
			];
			FileReference slnFilePath = FileReference.Combine(PrimaryProjectPath, solutionName + ".sln");

			DotNetVisualStudioSolutionBuilder builder = new(slnFilePath.Directory, rootFolder, solutionCombinations, debugPredicate, logger);
			bool success = WriteSolutionFiles(slnFilePath, writeSln, forSlnx => builder.BuildSolution(Settings.ProjectFileFormat, forSlnx), logger);

			// Save a solution config file which selects the development configuration by default.
			// .suo file writable only on Windows, requires ole32
			const string DefaultDotNetConfiguration = "Development";
			if (Settings.WriteSolutionOptionFile && OperatingSystem.IsWindows() &&
				solutionConfigurations.Contains(DefaultDotNetConfiguration, StringComparer.OrdinalIgnoreCase))
			{
				WriteSolutionOptionFile(solutionName, $"{DefaultDotNetConfiguration}|Any CPU", startupProject: null);
			}

			return success;
		}

		/// <summary>
		/// Composes a string to use for the Visual Studio solution configuration, given a build configuration and target rules configuration name
		/// </summary>
		/// <param name="configuration">The build configuration</param>
		/// <param name="targetType">The type of target being built</param>
		/// <param name="makeProjectPerTarget">True if we are making one project per target type, instead of rolling them into the configs</param>
		/// <returns>The generated solution configuration name</returns>
		static string MakeSolutionConfigurationName(UnrealTargetConfiguration configuration, TargetType targetType, bool makeProjectPerTarget)
		{
			string solutionConfigName = configuration.ToString();

			if (!makeProjectPerTarget)
			{
				// Don't bother postfixing "Game" or "Program" -- that will be the default when using "Debug", "Development", etc.
				// Also don't postfix "RocketGame" when we're building Rocket game projects.  That's the only type of game there is in that case!
				if (targetType != TargetType.Game && targetType != TargetType.Program)
				{
					solutionConfigName += " " + targetType.ToString();
				}
			}

			return solutionConfigName;
		}

		/// <summary>
		/// Creates a name-based UUIDv8 from the SHA-256 of the input, as in RFC 9562 appendix B.2.
		/// </summary>
		/// <param name="input">Bytes to hash</param>
		/// <returns>The generated GUID</returns>
		static Guid MakeSha256Guid(ReadOnlySpan<byte> input)
		{
			Span<byte> hash = stackalloc byte[SHA256.HashSizeInBytes];
			SHA256.HashData(input, hash);
			hash[6] = (byte)(0x80 | (hash[6] & 0x0f)); // 0b1000'xxxx Version 8 UUID
			hash[8] = (byte)(0x80 | (hash[8] & 0x3f)); // 0b10xx'xxxx RFC 9562 variant
			return new Guid(hash[..16], bigEndian: true);
		}

		/// <summary>
		/// Creates a name-based GUID for text within a namespace.
		/// </summary>
		/// <param name="namespaceGuid">Namespace the text belongs to</param>
		/// <param name="text">Name to hash</param>
		/// <returns>The generated GUID</returns>
		public static Guid MakeSha256Guid(Guid namespaceGuid, string text)
		{
			byte[] input = new byte[16 + Encoding.UTF8.GetByteCount(text)];
			namespaceGuid.TryWriteBytes(input, bigEndian: true, out _);
			Encoding.UTF8.GetBytes(text, input.AsSpan(16));
			return MakeSha256Guid(input);
		}

		/// <summary>
		/// Creates a name-based GUID for text.
		/// </summary>
		/// <param name="text">Name to hash</param>
		/// <returns>The generated GUID</returns>
		public static Guid MakeSha256Guid(string text)
		{
			return MakeSha256Guid(Encoding.UTF8.GetBytes(text));
		}

		private void WriteCommonPropsFile(ILogger logger)
		{
			if (!OperatingSystem.IsWindows())
			{
				logger.LogInformation("Unable to compute VC include paths on non-Windows host");
			}

			string? systemIncludePaths = GetDefaultSystemIncludePaths(Settings.ProjectFileFormat, SupportedPlatforms.Contains(UnrealTargetPlatform.Win64), logger);
			WriteCommonPropsFile(IntermediateProjectFilesPath, Settings.ProjectFileFormat, systemIncludePaths, logger);

			Utils.WriteFileIfChanged(FileReference.Combine(IntermediateProjectFilesPath, GetNMakeCommandLinesPropsFileName(NMakeCommandLineKind.Standard)), GetNMakeCommandLinesPropsContent(NMakeCommandLineKind.Standard), logger);
			Utils.WriteFileIfChanged(FileReference.Combine(IntermediateProjectFilesPath, GetNMakeCommandLinesPropsFileName(NMakeCommandLineKind.Test)), GetNMakeCommandLinesPropsContent(NMakeCommandLineKind.Test), logger);
		}

		/// <summary>
		/// Gets the default system include paths of the Win64 compiler for IntelliSense
		/// </summary>
		/// <param name="projectFileFormat">Visual Studio version of the project files</param>
		/// <param name="supportsWin64">Whether the supported platforms contain Win64</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>The paths separated by ';', or null on other hosts than Windows or without Win64</returns>
		internal static string? GetDefaultSystemIncludePaths(VCProjectFileFormat projectFileFormat, bool supportsWin64, ILogger logger)
		{
			if (OperatingSystem.IsWindows() && supportsWin64)
			{
				return VCToolChain.GetVCIncludePaths(UnrealTargetPlatform.Win64, GetCompilerForIntellisense(projectFileFormat), WindowsCompiler.Default, null, null, logger);
			}
			return null;
		}

		/// <summary>
		/// Writes UECommon.props, the property sheet that every C++ project imports
		/// </summary>
		/// <param name="outputDirectory">Directory to write the file to</param>
		/// <param name="projectFileFormat">Visual Studio version of the project files</param>
		/// <param name="systemIncludePaths">The default system include paths separated by ';', or null to write none. Ignored on other hosts than Windows.</param>
		/// <param name="logger">Logger for output</param>
		internal static void WriteCommonPropsFile(DirectoryReference outputDirectory, VCProjectFileFormat projectFileFormat, string? systemIncludePaths, ILogger logger)
		{
			Utils.WriteFileIfChanged(FileReference.Combine(outputDirectory, "UECommon.props"), GetCommonPropsContent(projectFileFormat, OperatingSystem.IsWindows(), systemIncludePaths), logger);
		}

		/// <summary>
		/// Gets the property sheet that every C++ project imports, with the globals, the configuration defaults and the values of invalid configurations
		/// </summary>
		/// <param name="projectFileFormat">Visual Studio version of the project files</param>
		/// <param name="isWindowsHost">Whether the host is Windows. Other hosts write an empty value for the default system include paths.</param>
		/// <param name="systemIncludePaths">The default system include paths separated by ';', or null to write none. Ignored on other hosts than Windows.</param>
		/// <returns>Content of the property sheet</returns>
		internal static string GetCommonPropsContent(VCProjectFileFormat projectFileFormat, bool isWindowsHost, string? systemIncludePaths)
		{
			ProjectRootElement root = MSBuildFile.Create();

			// Project globals (project GUID, project type, SCC bindings, etc)
			{
				string toolVersionString = GetProjectFileToolVersionString(projectFileFormat);
				ProjectPropertyGroupElement globals = MSBuildFile.AppendPropertyGroup(root, label: "Globals");
				globals.AddProperty("Keyword", "MakeFileProj");
				globals.AddProperty("PlatformToolset", GetProjectFilePlatformToolsetVersionString(projectFileFormat));
				globals.AddProperty("MinimumVisualStudioVersion", toolVersionString);
				globals.AddProperty("VCProjectVersion", toolVersionString);
				globals.AddProperty("NMakeUseOemCodePage", "true"); // Fixes mojibake with non-Latin character sets (UE-102825)
				globals.AddProperty("TargetRuntime", "Native");
			}

			// Write the default configuration info
			ProjectPropertyGroupElement configuration = MSBuildFile.AppendPropertyGroup(root, label: "Configuration");
			configuration.AddProperty("ConfigurationType", PlatformProjectGenerator.DefaultPlatformConfigurationType);
			configuration.AddProperty("PlatformToolset", GetProjectFilePlatformToolsetVersionString(projectFileFormat));

			MSBuildFile.AppendImport(root, "$(VCTargetsPath)\\Microsoft.Cpp.Default.props");
			MSBuildFile.AppendImport(root, "$(VCTargetsPath)\\Microsoft.Cpp.props");

			// Write the common and invalid configuration values
			{
				const string InvalidMessage = "echo The selected platform/configuration is not valid for this target.";

				string projectRelativeUnusedDirectory = ProjectFile.NormalizeProjectPath(DirectoryReference.Combine(Unreal.EngineDirectory, "Intermediate", "Build", "Unused"));

				ProjectPropertyGroupElement common = MSBuildFile.AppendPropertyGroup(root);

				DirectoryReference batchFilesDirectory = DirectoryReference.Combine(Unreal.EngineDirectory, "Build", "BatchFiles");
				string BatchScript(string fileName) => ProjectFile.EscapePath(MSBuildEscaping.EscapeLiteral(ProjectFile.NormalizeProjectPath(FileReference.Combine(batchFilesDirectory, fileName))));
				common.AddProperty("BuildBatchScript", BatchScript("Build.bat"));
				common.AddProperty("RebuildBatchScript", BatchScript("Rebuild.bat"));
				common.AddProperty("CleanBatchScript", BatchScript("Clean.bat"));
				common.AddProperty("NMakeBuildCommandLine", InvalidMessage);
				common.AddProperty("NMakeReBuildCommandLine", InvalidMessage);
				common.AddProperty("NMakeCleanCommandLine", InvalidMessage);
				common.AddProperty("NMakeOutput", "Invalid Output");
				common.AddProperty("OutDir", MSBuildEscaping.EscapeLiteral(projectRelativeUnusedDirectory + Path.DirectorySeparatorChar));
				common.AddProperty("IntDir", MSBuildEscaping.EscapeLiteral(projectRelativeUnusedDirectory + Path.DirectorySeparatorChar));
				// NOTE: We are intentionally overriding defaults for these paths with empty strings.  We never want Visual Studio's
				//       defaults for these fields to be propagated, since they are version-sensitive paths that may not reflect
				//       the environment that UBT is building in.  We'll set these environment variables ourselves!
				// NOTE: We don't touch 'ExecutablePath' because that would result in Visual Studio clobbering the system "Path"
				//       environment variable
				common.AddProperty("IncludePath", String.Empty);
				common.AddProperty("ReferencePath", String.Empty);
				common.AddProperty("LibraryPath", String.Empty);
				common.AddProperty("LibraryWPath", String.Empty);
				common.AddProperty("SourcePath", String.Empty);
				common.AddProperty("ExcludePath", String.Empty);

				// Add all the default system include paths
				if (isWindowsHost)
				{
					if (systemIncludePaths != null)
					{
						// The paths come from the INCLUDE environment variable, so none of them contains a ';'
						common.AddProperty("DefaultSystemIncludePaths", String.Join(';', systemIncludePaths.Split(';').Select(MSBuildEscaping.EscapeLiteral)));
					}
				}
				else
				{
					common.AddProperty("DefaultSystemIncludePaths", String.Empty);
				}
			}

			// Write default import group
			ProjectImportGroupElement propertySheets = MSBuildFile.AppendImportGroup(root, "PropertySheets");
			MSBuildFile.AppendImport(propertySheets, "$(UserRootDir)\\Microsoft.Cpp.$(Platform).user.props", "exists('$(UserRootDir)\\Microsoft.Cpp.$(Platform).user.props')", "LocalAppDataPlatform");

			return MSBuildFile.Save(root);
		}

		/// <summary>
		/// Gets the name of the shared property sheet that derives the rebuild and clean command lines from the build command line
		/// </summary>
		/// <param name="kind">Kind of command lines the property sheet derives</param>
		/// <returns>File name of the property sheet, relative to the project files</returns>
		internal static string GetNMakeCommandLinesPropsFileName(NMakeCommandLineKind kind) => kind switch
		{
			NMakeCommandLineKind.Standard => "UENMakeCommandLines.props",
			NMakeCommandLineKind.Test => "UENMakeTestCommandLines.props",
			_ => throw new ArgumentOutOfRangeException(nameof(kind), kind, "Literal command lines have no property sheet"),
		};

		/// <summary>
		/// Gets the shared property sheet that derives the rebuild and clean command lines from the build command line.
		/// It must be imported after the per-configuration NMake property groups.
		/// </summary>
		/// <param name="kind">Kind of command lines to derive</param>
		/// <returns>Content of the property sheet</returns>
		internal static string GetNMakeCommandLinesPropsContent(NMakeCommandLineKind kind)
		{
			ProjectRootElement root = MSBuildFile.Create();
			// Configurations without a build batch file command line keep the invalid configuration values of UECommon.props
			ProjectPropertyGroupElement group = MSBuildFile.AppendPropertyGroup(root, "$(NMakeBuildCommandLine.StartsWith('$(BuildBatchScript) '))");
			switch (kind)
			{
				case NMakeCommandLineKind.Standard:
					group.AddProperty("NMakeReBuildCommandLine", "$(RebuildBatchScript)$(NMakeBuildCommandLine.Substring($(BuildBatchScript.Length)))");
					group.AddProperty("NMakeCleanCommandLine", "$(CleanBatchScript)$(NMakeBuildCommandLine.Substring($(BuildBatchScript.Length)))");
					break;
				case NMakeCommandLineKind.Test:
					group.AddProperty("NMakeReBuildCommandLine", "$(NMakeBuildCommandLine) -RebuildTests");
					group.AddProperty("NMakeCleanCommandLine", "$(NMakeBuildCommandLine) -CleanTests");
					break;
				default:
					throw new ArgumentOutOfRangeException(nameof(kind), kind, "Literal command lines have no property sheet");
			}
			return MSBuildFile.Save(root);
		}

		/// <summary>
		/// Writes the project files to disk
		/// </summary>
		/// <returns>True if successful</returns>
		protected override bool WriteProjectFiles(PlatformProjectGeneratorCollection platformProjectGenerators, ILogger logger)
		{
			VCProjectFile.ClearWrittenSharedPropsFiles();
			WriteCommonPropsFile(logger);

			if (!base.WriteProjectFiles(platformProjectGenerators, logger))
			{
				return false;
			}

			VCProjectFile.DeleteUnwrittenConfigurationPropsFiles(logger);

			if (AutomationProjectFiles.Count != 0)
			{
				// We cannot just use the IntermediateProjectFilesPath, as it can be changed to the project scope under "-Game" solution generation; AutomationTool.csproj always comes from
				// Engine/Source/Programs
				DirectoryReference engineSourceIntermediateProjectFilesPath = DirectoryReference.Combine(Unreal.EngineDirectory, "Intermediate", "ProjectFiles");
				Utils.WriteFileIfChanged(FileReference.Combine(engineSourceIntermediateProjectFilesPath, "AutomationTool.csproj.References"), GetAutomationToolReferencesContent(Settings.ProjectFileFormat, [.. AutomationProjectFiles.Select(x => x.ProjectFilePath)]), logger);
			}

			return true;
		}

		/// <summary>
		/// Gets the file that AutomationTool.csproj imports, which references the automation projects and deletes copies of their assemblies next to AutomationTool after a build
		/// </summary>
		/// <param name="projectFileFormat">Visual Studio version of the project files</param>
		/// <param name="automationProjects">The automation projects</param>
		/// <returns>Content of the file</returns>
		internal static string GetAutomationToolReferencesContent(VCProjectFileFormat projectFileFormat, IReadOnlyList<FileReference> automationProjects)
		{
			DirectoryReference automationToolDir = DirectoryReference.Combine(Unreal.EngineSourceDirectory, "Programs", "AutomationTool");
			DirectoryReference automationToolBinariesDir = DirectoryReference.Combine(Unreal.EngineDirectory, "Binaries", "DotNET", "AutomationTool");

			ProjectRootElement root = MSBuildFile.Create();
			root.ToolsVersion = GetProjectFileToolVersionString(projectFileFormat);
			root.DefaultTargets = "Build";

			ProjectItemGroupElement references = MSBuildFile.AppendItemGroup(root);
			foreach (FileReference automationProject in automationProjects)
			{
				MSBuildFile.AppendItem(references, "ProjectReference", automationProject.MakeRelativeTo(automationToolDir)).AddMetadata("Private", "false");
			}

			// Delete the private copied dlls in case they were ever next to the .exe - that is a bad place for them
			ProjectTargetElement cleanUpStaleDlls = MSBuildFile.AppendTarget(root, "CleanUpStaleDlls");
			cleanUpStaleDlls.AfterTargets = "Build";
			foreach (FileReference automationProject in automationProjects)
			{
				string baseFilename = FileReference.Combine(automationToolBinariesDir, automationProject.GetFileNameWithoutExtension()).FullName;
				foreach (string extension in (string[])[".dll", ".dll.config", ".pdb"])
				{
					cleanUpStaleDlls.AddTask("Delete").SetParameter("Files", baseFilename + extension);
				}
			}

			return MSBuildFile.Save(root);
		}

		protected override bool WritePrimaryProjectFile(ProjectFile? ubtProject, PlatformProjectGeneratorCollection platformProjectGenerators, ILogger logger)
		{
			using TelemetrySpan _ = UbtTracer.StartActiveSpan("Writing solution file");

			bool success = true;

			// Clone the root folder as we want to add visualizers to it for VS specifically.
			PrimaryProjectFolder rootFolderClone = SplitDotNetSolution ? RootFolder.CloneWhere(x => x is not VCSharpProjectFile) : new(RootFolder);

			// Get the path to the visualizers file. Try to make it relative to the solution directory, but fall back to a full path if it's a foreign project.
			FileReference visualizersFile = FileReference.Combine(Unreal.EngineDirectory, "Extras", "VisualStudioDebugging", "Unreal.natvis");
			FileReference visualizersStepFile = FileReference.Combine(Unreal.EngineDirectory, "Extras", "VisualStudioDebugging", "Unreal.natstepfilter");
			FileReference visualizersJustMyCodeFile = FileReference.Combine(Unreal.EngineDirectory, "Extras", "VisualStudioDebugging", "Unreal.natjmc");

			// Add the visualizers at the solution level
			PrimaryProjectFolder visualizers = rootFolderClone.AddSubFolder("Visualizers");
			visualizers.Files.AddRange([
				visualizersFile.MakeRelativeTo(PrimaryProjectPath),
					visualizersStepFile.MakeRelativeTo(PrimaryProjectPath),
					visualizersJustMyCodeFile.MakeRelativeTo(PrimaryProjectPath),
				]);

			// Solution configuration platforms. This is just a list of all of the platforms and configurations that
			// appear in Visual Studio's build configuration selector.
			List<VisualStudioPrimarySolutionProjectParams> projectParamsList;
			HashSet<UnrealTargetPlatform> platformsValidForProjects;
				CollectSolutionConfigurations(SupportedConfigurations, SupportedPlatforms, AllProjectFiles, MakeProjectPerTarget,
					out platformsValidForProjects, out projectParamsList);
			bool DebugPredicate(MSBuildProjectFile project) => Settings.BuildUBTInDebug && project == ubtProject;

			// Save the solution file
			FileReference slnFilePath = FileReference.Combine(PrimaryProjectPath, PrimaryProjectName + ".sln");
			PrimaryVisualStudioSolutionBuilder builder = new(
				slnFilePath.Directory,
				rootFolderClone,
				projectParamsList,
				platformProjectGenerators,
				[.. platformsValidForProjects],
				DebugPredicate,
				logger
			);

			success &= WriteSolutionFiles(slnFilePath, ShouldWriteSln(Settings.ProjectFileFormat, Settings.WriteOnlySlnxForVisualStudio2026), forSlnx => builder.BuildSolution(Settings.ProjectFileFormat, forSlnx), logger);

			// Save a solution config file which selects the development editor configuration by default.
			// .suo file writable only on Windows, requires ole32
			if (success && Settings.WriteSolutionOptionFile && OperatingSystem.IsWindows())
			{
				VisualStudioPrimarySolutionProjectParams? defaultConfig = projectParamsList.Find(x =>
					x.ProjectConfiguration == UnrealTargetConfiguration.Development &&
					x.ProjectPlatform == UnrealTargetPlatform.Win64 &&
					(x.ProjectArchitecture == null || x.ProjectArchitecture == UnrealArch.X64) &&
					(MakeProjectPerTarget || x.ProjectTargetType == TargetType.Editor));
				WriteSolutionOptionFile(PrimaryProjectName, defaultConfig?.SolutionConfigurationAndPlatform, DefaultProject);
			}

			if (success && Settings.WriteVsConfigFile && OperatingSystem.IsWindows())
			{
				success = WriteVsConfigFile(logger);
			}

			if (SplitDotNetSolution)
			{
				string dotNetSolutionName = $"DotNet_{PrimaryProjectName}";
				PrimaryProjectFolder dotNetRootFolder = RootFolder.CloneWhere(x => x is VCSharpProjectFile);
				if (!dotNetRootFolder.EnumerateAllDescendantProjects().Any())
				{
					logger.LogInformation("The {SolutionName} solution will not be generated as there are no C# projects.", dotNetSolutionName);
				}
				else if (CanWriteDotNetSolution(dotNetSolutionName, logger))
				{
					success &= WriteDotNetSolution(dotNetSolutionName, dotNetRootFolder, ShouldWriteSln(Settings.ProjectFileFormat, Settings.WriteOnlySlnxForVisualStudio2026), DebugPredicate, logger);
				}
			}

			return success;
		}

		/// <summary>
		/// Writes a solution options (.suo) file for the given solution, selecting the given configuration and startup project by default.
		/// Does nothing if the file already exists, since it stores the user's preferences.
		/// </summary>
		/// <param name="solutionName">Name of the solution without extension; the .sln and .slnx files share it</param>
		/// <param name="activeConfiguration">Solution configuration and platform to select by default (eg. "Development Editor|Win64"), or null to leave it unset</param>
		/// <param name="startupProject">Project to set as the startup project, or null to leave it unset. Ignored if ActiveConfiguration is null.</param>
		[SupportedOSPlatform("windows")]
		private void WriteSolutionOptionFile(string solutionName, string? activeConfiguration, ProjectFile? startupProject)
		{
			// Figure out the filename for the SUO file. VS will automatically import the options from earlier versions if necessary.
			FileReference solutionOptionsFileName = Settings.ProjectFileFormat switch
			{
				VCProjectFileFormat.VisualStudio2022 => FileReference.Combine(PrimaryProjectPath, ".vs", solutionName, "v17", ".suo"),
				VCProjectFileFormat.VisualStudio2026 => FileReference.Combine(PrimaryProjectPath, ".vs", solutionName, "v18", ".suo"),
				_ => throw new BuildException("Unsupported Visual Studio version"),
			};

			// Check it doesn't exist before overwriting it. Since these files store the user's preferences, it'd be bad form to overwrite them.
			if (!FileReference.Exists(solutionOptionsFileName))
			{
				DirectoryReference.CreateDirectory(solutionOptionsFileName.Directory);

				VCSolutionOptions options = new(Settings.ProjectFileFormat);

				// Set the default configuration and startup project
				if (activeConfiguration != null)
				{
					List<VCBinarySetting> settings = [new VCBinarySetting("ActiveCfg", activeConfiguration)];
					if (startupProject != null)
					{
						settings.Add(new VCBinarySetting("StartupProject", ((MSBuildProjectFile)startupProject).ProjectGUID.ToString("B")));
					}
					options.SetConfiguration(settings);
				}

				// Mark all the projects as closed by default, apart from the startup project
				VCSolutionExplorerState explorerState = new();
				options.SetExplorerState(explorerState);

				// Write the file
				if (options.Sections.Count > 0)
				{
					options.Write(solutionOptionsFileName.FullName);
				}
			}
		}

		private bool WriteVsConfigFile(ILogger logger)
		{
			StringBuilder vsConfigFileContent = new();

			vsConfigFileContent.AppendLine("{");
			vsConfigFileContent.AppendLine("  \"version\": \"1.0\",");
			vsConfigFileContent.AppendLine("  \"components\": [");
			IEnumerable<string> components = MicrosoftPlatformSDK.GetVisualStudioSuggestedComponents(Settings.ProjectFileFormat);
			string componentsString = String.Join($",{Environment.NewLine}    ", components.Select(x => $"\"{x}\""));
			vsConfigFileContent.AppendLine($"    {componentsString}");
			vsConfigFileContent.AppendLine("  ]");
			vsConfigFileContent.AppendLine("}");

			FileReference vsConfigFileName = FileReference.Combine(PrimaryProjectPath, ".vsconfig");
			return WriteFileIfChanged(vsConfigFileName.FullName, vsConfigFileContent.ToString(), logger);
		}

		public static void CollectSolutionConfigurations(List<UnrealTargetConfiguration> allConfigurations,
			List<UnrealTargetPlatform> allPlatforms, List<ProjectFile> allProjectFiles, bool makeProjectPerTarget,
			out HashSet<UnrealTargetPlatform> outValidPlatforms, out List<VisualStudioPrimarySolutionProjectParams> outSolutionVcxProjectParamsList)
		{
			outValidPlatforms = [];
			outSolutionVcxProjectParamsList = [];
			Dictionary<string, Tuple<UnrealTargetConfiguration, Tuple<ProjectTarget, TargetType>>> solutionConfigurationsValidForProjects = [];

			List<ProjectTarget> projectTargets = [.. allProjectFiles.Where(project => !project.IsStubProject).SelectMany(project => project.ProjectTargets.OfType<ProjectTarget>())];
			// Figure out the set of valid target configuration names
			foreach ((UnrealTargetConfiguration curConfiguration, UnrealTargetPlatform curPlatform, ProjectTarget projectTarget) in ProjectTargetMatrix.Enumerate(ProjectTargetMatrixPolicy.VCSolution, allConfigurations, allPlatforms, projectTargets))
			{
				outValidPlatforms.Add(curPlatform);

				// Default to a target configuration name of "Game", since that will collapse down to an empty string
				TargetType targetType = TargetType.Game;
				if (projectTarget.TargetRules != null)
				{
					if (!projectTarget.TargetRules.IsTestTarget)
					{
						targetType = projectTarget.TargetRules.Type;
					}
				}

				string solutionConfigName =
					MakeSolutionConfigurationName(curConfiguration, targetType, makeProjectPerTarget);
				solutionConfigurationsValidForProjects[solutionConfigName] =
					new Tuple<UnrealTargetConfiguration, Tuple<ProjectTarget, TargetType>>(curConfiguration, new Tuple<ProjectTarget, TargetType>(projectTarget, targetType));
			}

			foreach (UnrealTargetPlatform curPlatform in outValidPlatforms)
			{
				UEBuildPlatform? buildPlatform;
				if (UEBuildPlatform.TryGetBuildPlatform(curPlatform, out buildPlatform))
				{
					foreach (KeyValuePair<string, Tuple<UnrealTargetConfiguration, Tuple<ProjectTarget, TargetType>>> solutionConfigKeyValue in
						solutionConfigurationsValidForProjects)
					{
						ProjectTarget projectTarget = solutionConfigKeyValue.Value.Item2.Item1;

						void AddSolutionConfig(UnrealArch? arch, List<VisualStudioPrimarySolutionProjectParams> outSolutionConfigs, bool forceArchSuffix = false)
						{
							// e.g.  "Development|Win64 = Development|Win64"
							string solutionConfigName = solutionConfigKeyValue.Key;
							UnrealTargetConfiguration configuration = solutionConfigKeyValue.Value.Item1;
							TargetType targetType = solutionConfigKeyValue.Value.Item2.Item2;

							string solutionPlatformName = curPlatform.ToString();
							// We use RequiresArchitectureFilenames to determine whether the architecture suffix should be added.
							// This is used to tell us what the "default" architecture is.
							if (arch != null && (forceArchSuffix || buildPlatform.ArchitectureConfig.RequiresArchitectureFilenames(new UnrealArchitectures(arch.Value))))
							{
								solutionPlatformName += $"-{arch}";
							}

							string solutionConfigAndPlatformPair = solutionConfigName + "|" + solutionPlatformName;
							outSolutionConfigs.Add(
								new VisualStudioPrimarySolutionProjectParams(solutionConfigName, solutionPlatformName, configuration, curPlatform, targetType, arch));
						}

						UnrealArchitectures? architectures = GetPlatformArchitecturesToGenerate(buildPlatform, projectTarget);
						if (architectures == null)
						{
							AddSolutionConfig(null, outSolutionVcxProjectParamsList);
						}
						else
						{
							if (buildPlatform.ArchitectureConfig.Mode == UnrealArchitectureMode.SingleTargetLinkSeparately && buildPlatform.Platform == UnrealTargetPlatform.Android)
							{
								AddSolutionConfig(null, outSolutionVcxProjectParamsList);

								foreach (UnrealArch arch in buildPlatform.ArchitectureConfig.AllSupportedArchitectures.Architectures)
								{
									AddSolutionConfig(arch, outSolutionVcxProjectParamsList, true);
								}
							}
							else
							{
								foreach (UnrealArch arch in architectures.Architectures)
								{
									AddSolutionConfig(arch, outSolutionVcxProjectParamsList);
								}
							}
						}
					}
				}
			}

			// Sort the list of solution platform strings alphabetically (Visual Studio prefers it)
			outSolutionVcxProjectParamsList.Sort(
				new Comparison<VisualStudioPrimarySolutionProjectParams>(
					(x, y) =>
					{
						return String.Compare(x.SolutionConfigurationAndPlatform, y.SolutionConfigurationAndPlatform,
							StringComparison.OrdinalIgnoreCase);
					}
				)
			);
		}

		protected override void WriteDebugSolutionFiles(PlatformProjectGeneratorCollection platformProjectGenerators, DirectoryReference intermediateProjectFilesPath, ILogger logger)
		{
			//build and collect UnrealVS configuration
			StringBuilder unrealVSContent = new();
			foreach (UnrealTargetPlatform supportedPlatform in SupportedPlatforms)
			{
				PlatformProjectGenerator? projGenerator = platformProjectGenerators.GetPlatformProjectGenerator(supportedPlatform, true);
				projGenerator?.GetUnrealVSConfigurationEntries(unrealVSContent);
			}
			if (unrealVSContent.Length > 0)
			{
				unrealVSContent.Insert(0, "<UnrealVS>" + ProjectFileGenerator.NewLine);
				unrealVSContent.Append("</UnrealVS>" + ProjectFileGenerator.NewLine);

				string configFilePath = FileReference.Combine(intermediateProjectFilesPath, "UnrealVS.xml").FullName;
				/* bool bSuccess = */
				ProjectFileGenerator.WriteFileIfChanged(configFilePath, unrealVSContent.ToString(), logger);
			}
		}
	}

	/// <summary>
	/// IntelliSense values of one module, copied from its module environment
	/// </summary>
	/// <param name="Name">The name of the module</param>
	/// <param name="ModuleDirectory">The directory of the module rules</param>
	/// <param name="ModuleDirectories">The directories of the module, in module order</param>
	/// <param name="IntermediateDirectory">The intermediate directory of the module</param>
	/// <param name="Definitions">The preprocessor definitions of the environment</param>
	/// <param name="UserIncludePaths">The user include paths of the environment</param>
	/// <param name="SystemIncludePaths">The system include paths of the environment</param>
	/// <param name="ForceIncludeFiles">The forced include files of the environment</param>
	/// <param name="PrecompiledHeaderIncludeFilename">The precompiled header include of the environment, or null</param>
	/// <param name="CppStandard">The C++ standard of the module rules, or else of the environment</param>
	/// <param name="EnableCoroutines">Whether the environment enables coroutines</param>
	/// <param name="ToolchainDefines">The definitions and undefinitions that the toolchain adds to the compiler arguments of the module</param>
	internal sealed record VCIntelliSenseModule(string Name, DirectoryReference ModuleDirectory, IReadOnlyList<DirectoryReference> ModuleDirectories, DirectoryReference IntermediateDirectory, IReadOnlyList<string> Definitions, IReadOnlyList<DirectoryReference> UserIncludePaths, IReadOnlyList<DirectoryReference> SystemIncludePaths, IReadOnlyList<FileReference> ForceIncludeFiles, FileReference? PrecompiledHeaderIncludeFilename, CppStandardVersion CppStandard, bool EnableCoroutines, ToolchainDefines ToolchainDefines)
	{
		/// <summary>
		/// Copies the IntelliSense values of a module environment
		/// </summary>
		/// <param name="model">The model that created the module environment</param>
		/// <param name="moduleEnvironment">The module environment</param>
		/// <returns>The values, without a reference to the module, the target or the environment</returns>
		public static VCIntelliSenseModule Create(TargetModel model, TargetModuleEnvironment moduleEnvironment)
		{
			UEBuildModuleCPP module = moduleEnvironment.Module;
			CppCompileEnvironment environment = moduleEnvironment.CompileEnvironment;
			return new(module.Name, module.ModuleDirectory, [.. module.ModuleDirectories.Select(x => x.Location)], module.IntermediateDirectory, [.. environment.Definitions], [.. environment.UserIncludePaths], [.. environment.SystemIncludePaths], [.. environment.ForceIncludeFiles.Select(x => x.Location)], environment.PrecompiledHeaderIncludeFilename, module.Rules.CppStandard ?? environment.CppStandard, environment.EnableCoroutines, model.GetToolchainDefines(moduleEnvironment));
		}
	}

	/// <summary>
	/// IntelliSense values of the modules of one project file for one target, platform and configuration
	/// </summary>
	/// <param name="ProjectFile">The project file</param>
	/// <param name="Target">The target</param>
	/// <param name="Platform">The platform of the target</param>
	/// <param name="Configuration">The configuration of the target</param>
	/// <param name="Modules">The modules that map to the project file, in binary then module order</param>
	internal sealed record VCIntelliSenseCombination(ProjectFile ProjectFile, ProjectTarget Target, UnrealTargetPlatform Platform, UnrealTargetConfiguration Configuration, IReadOnlyList<VCIntelliSenseModule> Modules);

	/// <summary>
	/// Creates the IntelliSense requests of the default configurations of the targets of project files, and keeps the combination that each request reads
	/// </summary>
	internal sealed class VCIntelliSenseCombinationStore
	{
		private VCIntelliSenseCombination?[] _slots = [];

		/// <summary>
		/// The combinations that the requests of the last <see cref="CreateRequests"/> call read, in request order. A request whose target was not created has none
		/// </summary>
		public IReadOnlyList<VCIntelliSenseCombination> Combinations => [.. _slots.OfType<VCIntelliSenseCombination>()];

		/// <summary>
		/// Gets whether a configuration is a default IntelliSense configuration of a target type
		/// </summary>
		/// <param name="targetType">The target type, or null for a target without rules</param>
		/// <param name="configuration">The configuration</param>
		/// <returns>True for Debug, DebugGame and Development of an editor target, and for Development of any other target</returns>
		public static bool IsDefaultConfiguration(TargetType? targetType, UnrealTargetConfiguration configuration)
		{
			if (targetType == TargetType.Editor)
			{
				return configuration == UnrealTargetConfiguration.Debug || configuration == UnrealTargetConfiguration.DebugGame || configuration == UnrealTargetConfiguration.Development;
			}
			return configuration == UnrealTargetConfiguration.Development;
		}

		/// <summary>
		/// Clears the combinations, then creates one request per default configuration of each target of the project files of the given targets
		/// </summary>
		/// <param name="enabled">Whether to create the requests</param>
		/// <param name="targets">The targets whose project files get requests</param>
		/// <param name="configurations">The configurations of the matrix</param>
		/// <param name="platforms">The platforms of the matrix</param>
		/// <param name="arguments">The command-line arguments, which follow -precompile in the keys of targets that are not programs</param>
		/// <param name="usePrecompiled">Whether the targets use precompiled engine modules</param>
		/// <param name="generationContext">The project generation context of the keys</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>The requests in the order of the first target of each project file, then in the order of the Visual Studio project matrix of its targets</returns>
		public IReadOnlyList<IntelliSenseCombinationRequest> CreateRequests(bool enabled, IReadOnlyList<(ProjectFile ProjectFile, ProjectTarget Target)> targets, IReadOnlyList<UnrealTargetConfiguration> configurations, IReadOnlyList<UnrealTargetPlatform> platforms, IReadOnlyList<string> arguments, bool usePrecompiled, ProjectGenerationContext generationContext, ILogger logger)
		{
			_slots = [];
			if (!enabled)
			{
				return [];
			}

			List<(ProjectFile ProjectFile, ProjectTargetMatrixEntry Entry, TargetKey Key)> combinations = [];
			HashSet<ProjectFile> projectFiles = new(ReferenceEqualityComparer.Instance);
			foreach (ProjectFile projectFile in targets.Select(x => x.ProjectFile))
			{
				if (!projectFiles.Add(projectFile))
				{
					continue;
				}

				foreach (ProjectTargetMatrixEntry entry in ProjectTargetMatrix.Enumerate(ProjectTargetMatrixPolicy.VCProject, configurations, platforms, [.. projectFile.ProjectTargets.OfType<ProjectTarget>()]).Where(x => IsDefaultConfiguration(x.Target.TargetRules?.Type, x.Configuration)))
				{
					TargetKey key;
					try
					{
						key = IntelliSenseMergeConsumer.CreateKey(entry.Target, entry.Platform, arguments, usePrecompiled, generationContext) with { Configuration = entry.Configuration };
					}
					catch (Exception ex)
					{
						logger.LogWarning("Exception while creating build target for {Target}: {Ex}", entry.Target.Name, ex.ToString());
						continue;
					}

					combinations.Add((projectFile, entry, key));
				}
			}

			VCIntelliSenseCombination?[] slots = new VCIntelliSenseCombination?[combinations.Count];
			_slots = slots;
			return [.. combinations.Select((combination, slot) => new IntelliSenseCombinationRequest(combination.ProjectFile, combination.Key, (model, modules) => slots[slot] = new VCIntelliSenseCombination(combination.ProjectFile, combination.Entry.Target, combination.Entry.Platform, combination.Entry.Configuration, [.. modules.Select(x => VCIntelliSenseModule.Create(model, x))])))];
		}
	}
}
