// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Concurrent;
using System.Diagnostics.CodeAnalysis;
using System.IO.Hashing;
using System.Text;
using System.Text.RegularExpressions;
using System.Xml;
using EpicGames.Core;
using Microsoft.Build.Construction;
using Microsoft.Extensions.Logging;
using UnrealBuildBase;
using UnrealBuildTool.ProjectFiles.VisualStudio;
using static UnrealBuildTool.PlatformProjectGenerator;

namespace UnrealBuildTool
{
	/// <summary>
	/// Specifies the context for building an MSBuild project
	/// </summary>
	class MSBuildProjectContext
	{
		/// <summary>
		/// Name of the configuration
		/// </summary>
		public string ConfigurationName;

		/// <summary>
		/// Name of the platform
		/// </summary>
		public string PlatformName;

		/// <summary>
		/// Whether this context should be built by default
		/// </summary>
		public bool BuildByDefault;

		/// <summary>
		/// Whether this context should be deployed by default
		/// </summary>
		public bool DeployByDefault;

		/// <summary>
		/// Constructor
		/// </summary>
		/// <param name="configurationName">Name of this configuration</param>
		/// <param name="platformName">Name of this platform</param>
		public MSBuildProjectContext(string configurationName, string platformName)
		{
			ConfigurationName = configurationName;
			PlatformName = platformName;
		}

		/// <summary>
		/// The name of this context
		/// </summary>
		public string Name => String.Format("{0}|{1}", ConfigurationName, PlatformName);

		/// <summary>
		/// Serializes this context to a string for debugging
		/// </summary>
		/// <returns>Name of this context</returns>
		public override string ToString()
		{
			return Name;
		}
	}

	/// <summary>
	/// Represents an arbitrary MSBuild project
	/// </summary>
	abstract class MSBuildProjectFile : ProjectFile
	{
		/// The project file version string
		public const string VCProjectFileVersionString = "10.0.30319.1";

		/// The build configuration name to use for stub project configurations.  These are projects whose purpose
		/// is to make it easier for developers to find source files and to provide IntelliSense data for the module
		/// to Visual Studio
		public const string StubProjectConfigurationName = "BuiltWithUnrealBuildTool";

		/// The name of the Visual C++ platform to use for stub project configurations
		/// NOTE: We always use Win32 for the stub project's platform, since that is guaranteed to be supported by Visual Studio
		public const string StubProjectPlatformName = "Win64";

		/// <summary>
		/// The Guid representing the project type e.g. C# or C++
		/// </summary>
		public virtual string ProjectTypeGUID => throw new BuildException("Unrecognized type of project file for Visual Studio solution");

		static Guid PathNamespaceGuid { get; } = new Guid("2D8570D5-7FFC-4E6D-A9D7-E860E117D717");

		/// <summary>
		/// Constructs a new project file object
		/// </summary>
		/// <param name="initFilePath">The path to the project file on disk</param>
		/// <param name="baseDir">The base directory for files within this project</param>
		/// <param name="tryReadProjectGuid">Try read the project guid from already existsing file</param>
		public MSBuildProjectFile(FileReference initFilePath, DirectoryReference baseDir, bool tryReadProjectGuid)
			: base(initFilePath, baseDir)
		{
			// Each project gets its own GUID.  This is stored in the project file and referenced in the solution file.

			_projectGuid = new Lazy<Guid>(() =>
			{
				Guid projectGuid = Guid.Empty;
				// First, check to see if we have an existing file on disk.  If we do, then we'll try to preserve the
				// GUID by loading it from the existing file.
				if (tryReadProjectGuid && FileReference.Exists(ProjectFilePath))
				{
					try
					{
						projectGuid = InternalLoadGUIDFromExistingProject();
					}
					catch (Exception)
					{
						// Failed to find GUID, so just create a new one
						return VCProjectFileGenerator.MakeSha256Guid(PathNamespaceGuid, ProjectFilePath.FullName);
					}
				}

				if (projectGuid == Guid.Empty)
				{
					// Generate a brand new GUID
					projectGuid = VCProjectFileGenerator.MakeSha256Guid(PathNamespaceGuid, ProjectFilePath.FullName);
				}

				return projectGuid;
			});
		}

		/// <summary>
		/// Attempts to load the project's GUID from an existing project file on disk
		/// </summary>
		public Guid InternalLoadGUIDFromExistingProject()
		{
			// Only load GUIDs if we're in project generation mode.  Regular builds don't need GUIDs for anything.
			if (ProjectFileGenerator.GenerateProjectFiles)
			{
				XmlDocument doc = new();
				doc.Load(ProjectFilePath.FullName);

				// @todo projectfiles: Ideally we could do a better job about preserving GUIDs when only minor changes are made
				// to the project (such as adding a single new file.) It would make diffing changes much easier!

				// @todo projectfiles: Can we "seed" a GUID based off the project path and generate consistent GUIDs each time?

				XmlNodeList elements = doc.GetElementsByTagName("ProjectGuid");
				foreach (XmlElement? element in elements)
				{
					if (element == null)
					{
						continue;
					}

					return Guid.ParseExact(element.InnerText.Trim("{}".ToCharArray()), "D");
				}
			}

			return Guid.Empty;
		}

		public override void LoadGUIDFromExistingProject()
		{
			if (!FileReference.Exists(ProjectFilePath))
			{
				throw new Exception("Can't find project file " + ProjectFilePath);
			}
		}

		/// <summary>
		/// Get the project context for the given solution context
		/// </summary>
		/// <param name="solutionProjectParams">The solution project params to get a context for</param>
		/// <param name="platformProjectGenerators">Set of platform project generators</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>Project context matching the given solution context</returns>
		public abstract MSBuildProjectContext? GetMatchingProjectContext(
			VisualStudioPrimarySolutionProjectParams solutionProjectParams,
			PlatformProjectGeneratorCollection platformProjectGenerators,
			ILogger logger);

		/// <summary>
		/// Checks to see if the specified solution platform and configuration is able to map to this project
		/// </summary>
		/// <param name="projectTarget">The target that we're checking for a valid platform/config combination</param>
		/// <param name="platform">Platform</param>
		/// <param name="configuration">Configuration</param>
		/// <returns>True if this is a valid combination for this project, otherwise false</returns>
		public static bool IsValidProjectPlatformAndConfiguration(Project projectTarget, UnrealTargetPlatform platform, UnrealTargetConfiguration configuration)
		{
			return ProjectTargetMatrix.IsValidPlatformAndConfiguration(projectTarget, platform, configuration);
		}

		/// <summary>
		/// GUID for this Visual C++ project file
		/// </summary>
		public Guid ProjectGUID => _projectGuid.Value;

		readonly Lazy<Guid> _projectGuid;
	}

	internal partial class VCProjectFile : MSBuildProjectFile
	{
		readonly VCProjectFileFormat _projectFileFormat;
		readonly bool _usePrecompiled;
		readonly bool _makeProjectPerTarget;
		readonly string? _buildToolOverride;
		readonly Dictionary<DirectoryReference, string> _moduleDirToForceIncludePaths = [];
		readonly Dictionary<DirectoryReference, string?> _moduleDirToPchHeaderFile = [];
		readonly HashSet<DirectoryReference> _primaryModuleDirs = [];
		readonly List<string> _intermediateDirectoryTokens = [];
		readonly List<string> _generatedCodeDirectoryTokens = [];
		readonly VCProjectFileSettings _settings;

		/// This is the platform name that Visual Studio is always guaranteed to support.  We'll use this as
		/// a platform for any project configurations where our actual platform is not supported by the
		/// installed version of Visual Studio (e.g, "iOS")
		public const string DefaultPlatformName = "x64";

		// This is the GUID that Visual Studio uses to identify a C++ project file in the solution
		public override string ProjectTypeGUID => "{8BC9CEB8-8B4A-11D0-8D11-00A0C91BC942}";

		/// <summary>
		/// File name prefix of the shared property sheets that hold the platform configuration property groups
		/// </summary>
		internal const string ConfigurationPropsPrefix = "UEConfiguration";

		/// <summary>
		/// Name prefix of the properties of the include paths that several directories share
		/// </summary>
		internal const string CommonIncludeSearchPathsPropertyName = "AID";

		/// <summary>
		/// Name prefix of the properties that hold the shared include paths without tokens
		/// </summary>
		internal const string LiteralCommonIncludeSearchPathsPropertyName = "AIDL";

		/// <summary>
		/// Name prefix of the properties of the forced includes that several directories share
		/// </summary>
		internal const string CommonForceIncludePathsPropertyName = "FIF";

		/// <summary>
		/// Name prefix of the properties that hold the shared forced includes without tokens
		/// </summary>
		internal const string LiteralCommonForceIncludePathsPropertyName = "FIFL";

		/// <summary>
		/// Name prefix of the per-directory properties of the include paths
		/// </summary>
		internal const string IncludeSearchPathsPropertyName = "UEAID";

		/// <summary>
		/// Name prefix of the per-directory properties of the forced includes
		/// </summary>
		internal const string ForceIncludePathsPropertyName = "UEFIF";

		/// <summary>
		/// Name prefix of the per-directory properties of the precompiled header option
		/// </summary>
		internal const string PrecompiledHeaderOptionsPropertyName = "UEAO";

		/// <summary>
		/// Name of the property that holds the folder of the module intermediate folders, relative to the Intermediate\Build folder
		/// </summary>
		internal const string IntermediateDirectoryTokenName = "UEIntDir";

		/// <summary>
		/// Name of the property that holds the generated code folder of the target, relative to the Intermediate\Build folder
		/// </summary>
		internal const string GeneratedCodeDirectoryTokenName = "UEIncDir";

		/// <summary>
		/// Name of the property that holds the preprocessor definitions of the data set of the configuration
		/// </summary>
		internal const string DefinitionsPropertyName = "UEDefines";

		/// <summary>
		/// Shared property sheets written by the current generation
		/// </summary>
		static readonly ConcurrentDictionary<FileReference, byte> s_writtenSharedPropsFiles = [];

		/// <summary>
		/// Records a shared property sheet that a project of the current generation writes
		/// </summary>
		/// <param name="file">The property sheet</param>
		/// <returns>True if no other project of the current generation has recorded it</returns>
		internal static bool TryAddWrittenSharedPropsFile(FileReference file) => s_writtenSharedPropsFiles.TryAdd(file, 0);

		/// <summary>
		/// Forgets the shared property sheets of earlier generations
		/// </summary>
		internal static void ClearWrittenSharedPropsFiles() => s_writtenSharedPropsFiles.Clear();

		/// <summary>
		/// Matches the file names that GetSharedPropsFileName gives configuration property sheets
		/// </summary>
		/// <returns>The regular expression</returns>
		[GeneratedRegex(@"^" + ConfigurationPropsPrefix + @"\.[0-9A-F]{16}\.props$")]
		private static partial Regex ConfigurationPropsFileNameRegex();

		/// <summary>
		/// Deletes the configuration property sheets that the current generation did not write, in each folder that it wrote one to
		/// </summary>
		/// <param name="logger">Logger for output</param>
		internal static void DeleteUnwrittenConfigurationPropsFiles(ILogger logger)
		{
			foreach (DirectoryReference directory in s_writtenSharedPropsFiles.Keys.Select(file => file.Directory).Distinct())
			{
				foreach (FileReference file in DirectoryReference.EnumerateFiles(directory, $"{ConfigurationPropsPrefix}.*.props"))
				{
					if (s_writtenSharedPropsFiles.ContainsKey(file) || !ConfigurationPropsFileNameRegex().IsMatch(file.GetFileName()))
					{
						continue;
					}

					logger.LogDebug("Deleting stale property sheet {PropertySheet}", file);
					try
					{
						FileReference.Delete(file);
					}
					catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
					{
						logger.LogInformation("Unable to delete stale property sheet {PropertySheet}: {Message}", file, ex.Message);
						logger.LogDebug(ex, "Exception: {Ex}", ExceptionUtils.FormatExceptionDetails(ex));
					}
				}
			}
		}

		/// <summary>
		/// Gets the file name of a shared property sheet from its content
		/// </summary>
		/// <param name="prefix">File name prefix</param>
		/// <param name="content">Content of the property sheet</param>
		/// <returns>File name of the property sheet</returns>
		internal static string GetSharedPropsFileName(string prefix, string content) => $"{prefix}.{XxHash3.HashToUInt64(Encoding.UTF8.GetBytes(content)):X16}.props";

		/// <summary>
		/// Wraps property groups in a property sheet
		/// </summary>
		/// <param name="propertyGroups">Property group elements, which platform project generators write as text</param>
		/// <returns>Content of the property sheet</returns>
		internal static string GetConfigurationPropsContent(string propertyGroups) => MSBuildFile.Save(MSBuildFile.Parse($"<?xml version=\"1.0\" encoding=\"utf-8\"?><Project xmlns=\"{MSBuildFile.Namespace}\">{propertyGroups}</Project>"));

		/// <summary>
		/// Gets the kind of rebuild and clean command lines that all configurations of a project share
		/// </summary>
		/// <param name="kinds">Kind of each configuration</param>
		/// <returns>The kind shared by every configuration that is not literal, or literal if they differ or all are literal</returns>
		internal static NMakeCommandLineKind GetSharedNMakeCommandLineKind(IEnumerable<NMakeCommandLineKind> kinds)
		{
			NMakeCommandLineKind sharedKind = NMakeCommandLineKind.Literal;
			foreach (NMakeCommandLineKind kind in kinds)
			{
				if (kind != NMakeCommandLineKind.Literal)
				{
					if (sharedKind != NMakeCommandLineKind.Literal && sharedKind != kind)
					{
						return NMakeCommandLineKind.Literal;
					}
					sharedKind = kind;
				}
			}
			return sharedKind;
		}

		/// <summary>
		/// Constructs a new project file object
		/// </summary>
		/// <param name="filePath">The path to the project file on disk</param>
		/// <param name="baseDir">The base directory for files within this project</param>
		/// <param name="projectFileFormat">Visual C++ project file version</param>
		/// <param name="usePrecompiled">Whether to add the -UsePrecompiled argumemnt when building targets</param>
		/// <param name="makeProjectPerTarget">Whether to add roll the target type into the config (ie "Development Editor")</param>
		/// <param name="buildToolOverride">Optional arguments to pass to UBT when building</param>
		/// <param name="settings">Other settings</param>
		/// <param name="tryReadProjectGuid">Try read the project guid from already existsing file</param>
		public VCProjectFile(FileReference filePath, DirectoryReference baseDir, VCProjectFileFormat projectFileFormat, bool usePrecompiled, bool makeProjectPerTarget, string? buildToolOverride, VCProjectFileSettings settings, bool tryReadProjectGuid)
			: base(filePath, baseDir, tryReadProjectGuid)
		{
			_projectFileFormat = projectFileFormat;
			_usePrecompiled = usePrecompiled;
			_makeProjectPerTarget = makeProjectPerTarget;
			_buildToolOverride = buildToolOverride;
			_settings = settings;
		}

		/// <inheritdoc/>
		public override MSBuildProjectContext? GetMatchingProjectContext(
			VisualStudioPrimarySolutionProjectParams projectParams,
			PlatformProjectGeneratorCollection platformProjectGenerators,
			ILogger logger)
		{
			// Stub projects always build in the same configuration
			if (IsStubProject)
			{
				return new MSBuildProjectContext(StubProjectConfigurationName, StubProjectPlatformName);
			}

			// Have to match every solution configuration combination to a project configuration (or use the invalid one)
			string projectConfigurationName = "Invalid";

			// Get the default platform. If there were not valid platforms for this project, just use one that will always be available in VS.
			string projectPlatformName = _invalidConfigPlatformNames!.First();

			// Whether the configuration should be built automatically as part of the solution
			bool buildByDefault = false;

			// Whether this configuration should deploy by default (requires bBuildByDefault)
			bool deployByDefault = false;

			// Programs are built in editor configurations (since the editor is like a desktop program too) and game configurations (since we omit the "game" qualification in the configuration name).
			bool isProgramProject = ProjectTargets.Count != 0 && ProjectTargets[0].TargetRules != null && ProjectTargets[0].TargetRules!.Type == TargetType.Program;
			{
				// Get the target type we expect to find for this project
				TargetType targetConfigurationName = projectParams.ProjectTargetType;
				if (isProgramProject)
				{
					targetConfigurationName = TargetType.Program;
				}
				else if (projectParams.ProjectTargetType == TargetType.Program)
				{
					targetConfigurationName = TargetType.Game;
				}

				// Now, we want to find a target in this project that maps to the current solution config combination.  Only up to one target should
				// and every solution config combination should map to at least one target in one project (otherwise we shouldn't have added it!).
				List<Project> matchingProjectTargets = [];
				foreach (Project projectTarget in ProjectTargets)
				{
					if (ProjectTargetMatrix.IsValidPlatformAndConfiguration(projectTarget, projectParams.ProjectPlatform, projectParams.ProjectConfiguration))
					{
						if (projectTarget.TargetRules != null)
						{
							if (_makeProjectPerTarget || targetConfigurationName == projectTarget.TargetRules.Type)
							{
								matchingProjectTargets.Add(projectTarget);
							}
						}
						else
						{
							if (ShouldBuildForAllSolutionTargets || targetConfigurationName == TargetType.Game)
							{
								matchingProjectTargets.Add(projectTarget);
							}
						}
					}
				}

				// Always allow SCW and UnrealLighmass to build in editor configurations
				if (matchingProjectTargets.Count == 0 && projectParams.ProjectTargetType == TargetType.Editor && projectParams.ProjectPlatform == UnrealTargetPlatform.Win64)
				{
					foreach (Project projectTarget in ProjectTargets)
					{
						string targetName = ProjectTargets[0].TargetRules!.Name;
						if (targetName == "ShaderCompileWorker")
						{
							matchingProjectTargets.Add(projectTarget);
							break;
						}
					}
				}

				// Make sure there's only one matching project target
				if (matchingProjectTargets.Count > 1)
				{
					throw new BuildException(
						"Not expecting more than one target for project {0} to match solution configuration {1} {2} {3}",
						ProjectFilePath,
						projectParams.ProjectTargetType,
						projectParams.ProjectConfiguration,
						projectParams.ProjectPlatform);
				}

				// If we found a matching project, get matching configuration
				if (matchingProjectTargets.Count == 1)
				{
					// Get the matching target
					Project matchingProjectTarget = matchingProjectTargets[0];

					// If the project wants to always build in "Development", regardless of what the solution configuration is set to, then we'll do that here.
					UnrealTargetConfiguration projectConfiguration = projectParams.ProjectConfiguration;
					if (matchingProjectTarget.ForceDevelopmentConfiguration && projectParams.ProjectTargetType != TargetType.Game)
					{
						projectConfiguration = UnrealTargetConfiguration.Development;
					}

					// Get the matching project configuration
					UnrealTargetPlatform projectPlatform = projectParams.ProjectPlatform;
					if (IsStubProject)
					{
						if (projectConfiguration != UnrealTargetConfiguration.Unknown)
						{
							throw new BuildException("Stub project was expecting platform and configuration type to be set to Unknown");
						}
						projectConfigurationName = StubProjectConfigurationName;
						projectPlatformName = StubProjectPlatformName;
					}
					else
					{
						if (_projectConfigAndTargetCombinations == null)
						{
							throw new BuildException("Project config and target combinations has not been populated.");
						}

						ProjectConfigAndTargetCombination? combination = _projectConfigAndTargetCombinations.FirstOrDefault(
							projectPlatform == UnrealTargetPlatform.Android && projectParams.ProjectArchitecture == null ?
								// Match first preferred Architecture if none is provided
								combination =>
									combination.Platform == projectPlatform &&
									combination.Configuration == projectConfiguration &&
									combination.ProjectTarget == matchingProjectTarget :
								combination =>
									combination.Platform == projectPlatform &&
									combination.Configuration == projectConfiguration &&
									combination.ProjectTarget == matchingProjectTarget &&
									combination.Architecture == projectParams.ProjectArchitecture);

						if (combination == null)
						{
							if (projectPlatform == UnrealTargetPlatform.Android)
							{
								// ok for Android not to find the architecture
								return null;
							}
							throw new BuildException("Could not find the project config/platform combination in the generated list.");
						}

						projectPlatformName = combination.ProjectPlatformName;
						projectConfigurationName = combination.ProjectConfigurationName;
					}

					// Set whether this project configuration should be built when the user initiates "build solution"
					if (ShouldBuildByDefaultForSolutionTargets)
					{
						// Some targets are "dummy targets"; they only exist to show user friendly errors in VS. Weed them out here, and don't set them to build by default.
						List<UnrealTargetPlatform>? supportedPlatforms = null;
						if (matchingProjectTarget.TargetRules != null)
						{
							supportedPlatforms = [.. matchingProjectTarget.SupportedPlatforms];
						}
						if (supportedPlatforms == null || supportedPlatforms.Contains(projectParams.ProjectPlatform))
						{
							buildByDefault = true;

							PlatformProjectGenerator? projGen = platformProjectGenerators.GetPlatformProjectGenerator(projectParams.ProjectPlatform, true);
							if (matchingProjectTarget.ProjectDeploys ||
								((projGen != null) && (projGen.GetVisualStudioDeploymentEnabled(new VSSettings(projectPlatform, projectConfiguration, _projectFileFormat, projectParams.ProjectArchitecture)) == true)))
							{
								deployByDefault = true;
							}
						}
					}
				}
			}

			return new MSBuildProjectContext(projectConfigurationName, projectPlatformName) { BuildByDefault = buildByDefault, DeployByDefault = deployByDefault };
		}

		class ProjectConfigAndTargetCombination
		{
			public readonly UnrealTargetPlatform? Platform;
			public readonly UnrealTargetConfiguration Configuration;
			public readonly string ProjectPlatformName;
			public readonly string ProjectConfigurationName;
			public readonly ProjectTarget? ProjectTarget;
			public readonly UnrealArch? Architecture;

			public ProjectConfigAndTargetCombination(UnrealTargetPlatform? inPlatform, UnrealTargetConfiguration inConfiguration, string inProjectPlatformName, string inProjectConfigurationName, ProjectTarget? inProjectTarget, UnrealArch? inArchitecture)
			{
				Platform = inPlatform;
				Configuration = inConfiguration;
				ProjectPlatformName = inProjectPlatformName;
				ProjectConfigurationName = inProjectConfigurationName;
				ProjectTarget = inProjectTarget;
				Architecture = inArchitecture;
			}

			public string? ProjectConfigurationAndPlatformName => (ProjectPlatformName == null) ? null : (ProjectConfigurationName + "|" + ProjectPlatformName);

			public override string ToString()
			{
				return $"{ProjectTarget} {Platform} {Configuration} {Architecture}".Trim();
			}
		}

		/// <inheritdoc/>
		public override void AddModuleForIntelliSense(UEBuildModuleCPP module, CppCompileEnvironment compileEnvironment)
		{
			base.AddModuleForIntelliSense(module, compileEnvironment);
			if (_settings.PerConfigurationIntelliSense)
			{
				AddTokenCandidates(_intermediateDirectoryTokens, _generatedCodeDirectoryTokens, module.IntermediateDirectory, compileEnvironment.UserIncludePaths.Concat(compileEnvironment.SystemIncludePaths));
			}

			if (_settings.UsePerFileIntellisense)
			{
				AddModuleForceIncludes(_moduleDirToForceIncludePaths, _moduleDirToPchHeaderFile, _primaryModuleDirs, module.ModuleDirectory, module.ModuleDirectories.Select(x => x.Location), compileEnvironment.ForceIncludeFiles.Select(x => x.Location), compileEnvironment.PrecompiledHeaderIncludeFilename);
			}
		}

		/// <summary>
		/// Sets the forced include text and the precompiled header of each directory of a module
		/// </summary>
		/// <param name="moduleDirToForceIncludePaths">The forced include text by module directory</param>
		/// <param name="moduleDirToPchHeaderFile">The precompiled header by module directory, where null stops the lookup in parent directories</param>
		/// <param name="primaryModuleDirs">The directories that are the rules directory of a module added before</param>
		/// <param name="moduleDirectory">The directory of the module rules</param>
		/// <param name="moduleDirectories">The directories of the module</param>
		/// <param name="forceIncludeFiles">The forced include files of the module</param>
		/// <param name="precompiledHeaderIncludeFilename">The precompiled header include of the module, or null</param>
		internal static void AddModuleForceIncludes(Dictionary<DirectoryReference, string> moduleDirToForceIncludePaths, Dictionary<DirectoryReference, string?> moduleDirToPchHeaderFile, HashSet<DirectoryReference> primaryModuleDirs, DirectoryReference moduleDirectory, IEnumerable<DirectoryReference> moduleDirectories, IEnumerable<FileReference> forceIncludeFiles, FileReference? precompiledHeaderIncludeFilename)
		{
			List<string> forceIncludePaths = [.. forceIncludeFiles.Select(InsertPathVariables)];
			string? pchHeaderFile = null;
			if (precompiledHeaderIncludeFilename != null)
			{
				pchHeaderFile = InsertPathVariables(precompiledHeaderIncludeFilename);
				forceIncludePaths.Insert(0, pchHeaderFile);
			}
			string forceIncludePathsString = String.Join(";", forceIncludePaths);

			foreach (DirectoryReference directory in moduleDirectories)
			{
				// A module that adds another module's directory (such as a test module) must not replace that module's settings
				if (directory == moduleDirectory)
				{
					if (primaryModuleDirs.Add(directory))
					{
						moduleDirToPchHeaderFile.Remove(directory);
					}
				}
				else if (primaryModuleDirs.Contains(directory))
				{
					continue;
				}

				if (pchHeaderFile != null)
				{
					moduleDirToPchHeaderFile[directory] = pchHeaderFile;
				}
				else if (directory != moduleDirectory)
				{
					// Stops the PCH lookup here, so files in this directory do not take the PCH of a module in a parent directory
					moduleDirToPchHeaderFile[directory] = null;
				}
				moduleDirToForceIncludePaths[directory] = forceIncludePathsString;
			}
		}

		/// <summary>
		/// Adds the token values of a module to the token candidates
		/// </summary>
		/// <param name="intermediateDirectoryTokens">Receives the intermediate directory token of the module, if it has one</param>
		/// <param name="generatedCodeDirectoryTokens">Receives each distinct generated code directory token of the include paths</param>
		/// <param name="intermediateDirectory">The intermediate directory of the module</param>
		/// <param name="includePaths">The user and system include paths of the module</param>
		static void AddTokenCandidates(List<string> intermediateDirectoryTokens, List<string> generatedCodeDirectoryTokens, DirectoryReference intermediateDirectory, IEnumerable<DirectoryReference> includePaths)
		{
			string? intermediateDirectoryToken = GetIntermediateDirectoryToken(intermediateDirectory);
			if (intermediateDirectoryToken != null)
			{
				intermediateDirectoryTokens.Add(intermediateDirectoryToken);
			}
			generatedCodeDirectoryTokens.AddRange(GetGeneratedCodeDirectoryTokens(includePaths).Distinct(StringComparer.Ordinal));
		}

		/// <summary>
		/// Gets the index that follows the last Intermediate\Build segment pair of a path and its separator
		/// </summary>
		/// <param name="path">The full path</param>
		/// <returns>The index, or -1 when the path has no such pair or ends with it</returns>
		static int GetIndexAfterBuildFolder(string path)
		{
			string buildFolder = $"{Path.DirectorySeparatorChar}Intermediate{Path.DirectorySeparatorChar}Build";
			if (path.EndsWith(buildFolder, StringComparison.Ordinal))
			{
				return -1;
			}
			int index = path.LastIndexOf(buildFolder + Path.DirectorySeparatorChar, StringComparison.Ordinal);
			return index < 0 ? -1 : index + buildFolder.Length + 1;
		}

		/// <summary>
		/// Gets the intermediate directory token of a module: the folder of its intermediate folder, relative to the last Intermediate\Build folder
		/// </summary>
		/// <param name="moduleIntermediateDirectory">The intermediate folder of the module</param>
		/// <returns>The relative path with native separators, or null when the parent folder holds no Intermediate\Build pair or is that pair</returns>
		internal static string? GetIntermediateDirectoryToken(DirectoryReference moduleIntermediateDirectory)
		{
			DirectoryReference? parentDirectory = moduleIntermediateDirectory.ParentDirectory;
			if (parentDirectory == null)
			{
				return null;
			}
			int index = GetIndexAfterBuildFolder(parentDirectory.FullName);
			return index < 0 ? null : parentDirectory.FullName.Substring(index);
		}

		/// <summary>
		/// Gets the generated code directory tokens of include paths: the first three folders after the last Intermediate\Build folder, when the third is Inc
		/// </summary>
		/// <param name="includePaths">The include paths</param>
		/// <returns>A relative path with native separators for each include path in a generated code folder, in include path order</returns>
		internal static IEnumerable<string> GetGeneratedCodeDirectoryTokens(IEnumerable<DirectoryReference> includePaths)
		{
			const string GeneratedCodeFolderName = "Inc";
			foreach (DirectoryReference includePath in includePaths)
			{
				string path = includePath.FullName;
				int start = GetIndexAfterBuildFolder(path);
				int secondSeparator = start < 0 ? -1 : path.IndexOf(Path.DirectorySeparatorChar, start);
				int thirdSegment = secondSeparator < 0 ? -1 : path.IndexOf(Path.DirectorySeparatorChar, secondSeparator + 1) + 1;
				if (thirdSegment <= 0)
				{
					continue;
				}
				int end = path.IndexOf(Path.DirectorySeparatorChar, thirdSegment);
				end = end < 0 ? path.Length : end;
				if (end - thirdSegment == GeneratedCodeFolderName.Length && String.CompareOrdinal(path, thirdSegment, GeneratedCodeFolderName, 0, GeneratedCodeFolderName.Length) == 0)
				{
					yield return path.Substring(start, end - start);
				}
			}
		}

		/// <summary>
		/// Gets the most frequent of a list of token values
		/// </summary>
		/// <param name="values">The token values</param>
		/// <returns>The most frequent value, the ordinally smallest of equally frequent values, or null for no values</returns>
		internal static string? GetMostFrequentToken(IEnumerable<string> values) => values.GroupBy(x => x, StringComparer.Ordinal).OrderByDescending(x => x.Count()).ThenBy(x => x.Key, StringComparer.Ordinal).Select(x => x.Key).FirstOrDefault();

		/// <summary>
		/// Replaces the token value that follows the last Intermediate\Build folder of a path, the leading ..\Build folder of a relative path or the leading $(SolutionDir)Intermediate\Build folder, with a reference to the token property
		/// </summary>
		/// <param name="path">The path as written to the project file</param>
		/// <param name="tokenName">The name of the token property</param>
		/// <param name="tokenValue">The token value, or null</param>
		/// <returns>The path with the token reference, or the path unchanged when the value is null or empty or does not follow the folder as whole folders</returns>
		internal static string InsertToken(string path, string tokenName, string? tokenValue)
		{
			if (String.IsNullOrEmpty(tokenValue))
			{
				return path;
			}

			char separator = Path.DirectorySeparatorChar;
			string buildFolder = $"{separator}Intermediate{separator}Build{separator}";
			string relativeBuildFolder = $"..{separator}Build{separator}";
			string solutionBuildFolder = $"$(SolutionDir)Intermediate{separator}Build{separator}";
			int start = path.LastIndexOf(buildFolder, StringComparison.Ordinal);
			if (start >= 0)
			{
				start += buildFolder.Length;
			}
			else if (path.StartsWith(relativeBuildFolder, StringComparison.Ordinal))
			{
				start = relativeBuildFolder.Length;
			}
			else if (path.StartsWith(solutionBuildFolder, StringComparison.Ordinal))
			{
				start = solutionBuildFolder.Length;
			}
			else
			{
				return path;
			}

			string value = MSBuildEscaping.EscapeLiteral(tokenValue);
			int end = start + value.Length;
			if (end < path.Length && path[end] == separator && String.CompareOrdinal(path, start, value, 0, value.Length) == 0)
			{
				return $"{path.Substring(0, start)}$({tokenName}){path.Substring(end)}";
			}
			return path;
		}

		/// <summary>
		/// Replaces the token values of a path with references to the token properties of a data set
		/// </summary>
		/// <param name="path">The path as written to the project file</param>
		/// <param name="data">The data set that holds the token values</param>
		/// <returns>The path with the intermediate directory token, then the generated code directory token inserted</returns>
		static string InsertTokens(string path, VCIntelliSenseData data) => InsertToken(InsertToken(path, IntermediateDirectoryTokenName, data.IntermediateDirectoryToken), GeneratedCodeDirectoryTokenName, data.GeneratedCodeDirectoryToken);

		/// <summary>
		/// Replaces the token references of a path with the token values of a data set
		/// </summary>
		/// <param name="path">The path with token references</param>
		/// <param name="data">The data set that holds the token values</param>
		/// <returns>The path as written without tokens</returns>
		static string RemoveTokens(string path, VCIntelliSenseData data) => RemoveToken(RemoveToken(path, IntermediateDirectoryTokenName, data.IntermediateDirectoryToken), GeneratedCodeDirectoryTokenName, data.GeneratedCodeDirectoryToken);

		/// <summary>
		/// Replaces the references to a token property with the token value
		/// </summary>
		/// <param name="path">The path with token references</param>
		/// <param name="tokenName">The name of the token property</param>
		/// <param name="tokenValue">The token value, or null</param>
		/// <returns>The path with the escaped token value in place of each reference, or the path unchanged when the value is null or empty</returns>
		static string RemoveToken(string path, string tokenName, string? tokenValue) => String.IsNullOrEmpty(tokenValue) ? path : path.Replace($"$({tokenName})", MSBuildEscaping.EscapeLiteral(tokenValue), StringComparison.Ordinal);

		/// <summary>
		/// Replaces the token values of each entry of a semicolon-separated list with references to the token properties of a data set
		/// </summary>
		/// <param name="paths">The semicolon-separated paths</param>
		/// <param name="data">The data set that holds the token values</param>
		/// <returns>The list with the tokens inserted in each entry, in the same order</returns>
		static string InsertTokensInList(string paths, VCIntelliSenseData data) => String.Join(';', paths.Split(';').Select(x => InsertTokens(x, data)));

		/// <summary>
		/// Gets the condition that matches any of a list of project configurations
		/// </summary>
		/// <param name="projectConfigurationAndPlatformNames">The 'Configuration|Platform' names of the project configurations</param>
		/// <returns>A comparison of '$(Configuration)|$(Platform)' with each name, joined with " or "</returns>
		internal static string GetConfigurationCondition(IEnumerable<string> projectConfigurationAndPlatformNames) => String.Join(" or ", projectConfigurationAndPlatformNames.Select(x => $"'$(Configuration)|$(Platform)'=='{x}'"));

		/// <summary>
		/// Finds the stored combination that holds the IntelliSense data of a project configuration
		/// </summary>
		/// <param name="combinations">The stored combinations</param>
		/// <param name="target">The target of the project configuration</param>
		/// <param name="platform">The platform of the project configuration</param>
		/// <param name="configuration">The configuration of the project configuration</param>
		/// <returns>The combination of the same target, platform and configuration, else the first Development combination of the target; null when neither exists or the combination has no modules</returns>
		internal static VCIntelliSenseCombination? FindCombination(IReadOnlyList<VCIntelliSenseCombination> combinations, ProjectTarget target, UnrealTargetPlatform platform, UnrealTargetConfiguration configuration)
		{
			VCIntelliSenseCombination? combination = combinations.FirstOrDefault(x => ReferenceEquals(x.Target, target) && x.Platform == platform && x.Configuration == configuration) ?? combinations.FirstOrDefault(x => ReferenceEquals(x.Target, target) && x.Configuration == UnrealTargetConfiguration.Development);
			return combination != null && combination.Modules.Count > 0 ? combination : null;
		}

		/// <summary>
		/// Appends a property group that sets the token properties and the definitions
		/// </summary>
		/// <param name="root">The project file</param>
		/// <param name="condition">The condition of the group, or null for an unconditioned group</param>
		/// <param name="intermediateDirectoryToken">The intermediate directory token, or null to leave it out</param>
		/// <param name="generatedCodeDirectoryToken">The generated code directory token, or null to leave it out</param>
		/// <param name="definitions">The escaped definitions text, or null to leave it out</param>
		internal static void AppendTokenGroup(ProjectRootElement root, string? condition, string? intermediateDirectoryToken, string? generatedCodeDirectoryToken, string? definitions)
		{
			if (intermediateDirectoryToken == null && generatedCodeDirectoryToken == null && definitions == null)
			{
				return;
			}

			ProjectPropertyGroupElement group = MSBuildFile.AppendPropertyGroup(root, condition);
			if (intermediateDirectoryToken != null)
			{
				group.AddProperty(IntermediateDirectoryTokenName, MSBuildEscaping.EscapeLiteral(intermediateDirectoryToken));
			}
			if (generatedCodeDirectoryToken != null)
			{
				group.AddProperty(GeneratedCodeDirectoryTokenName, MSBuildEscaping.EscapeLiteral(generatedCodeDirectoryToken));
			}
			if (definitions != null)
			{
				group.AddProperty(DefinitionsPropertyName, definitions);
			}
		}

		/// <summary>
		/// Gets the text that follows $(NMakePreprocessorDefinitions) for a list of definitions
		/// </summary>
		/// <param name="definitions">The preprocessor definitions</param>
		/// <returns>';' before each escaped definition from the first one that is not empty, or an empty string when there is none</returns>
		internal static string GetDefinitionsText(IReadOnlyList<string> definitions) => String.Concat(definitions.Select(MSBuildEscaping.EscapeLiteral).SkipWhile(x => x.Length == 0).Select(x => ";" + x));

		/// <summary>
		/// Creates the IntelliSense data of the modules of one combination, as adding the modules to a project file would
		/// </summary>
		/// <param name="modules">The modules of the combination</param>
		/// <param name="usePerFileIntelliSense">Whether to add the forced includes and precompiled headers of the module directories</param>
		/// <returns>The data set with its token values and no project configuration names</returns>
		internal static VCIntelliSenseData CreateIntelliSenseData(IReadOnlyList<VCIntelliSenseModule> modules, bool usePerFileIntelliSense)
		{
			Dictionary<DirectoryReference, ProjectFile.BuildEnvironment> baseDirToBuildEnvironment = [];
			Dictionary<DirectoryReference, string> moduleDirToForceIncludePaths = [];
			Dictionary<DirectoryReference, string?> moduleDirToPchHeaderFile = [];
			HashSet<DirectoryReference> primaryModuleDirs = [];
			List<string> definitions = [];
			HashSet<string> knownDefinitions = new(StringComparer.InvariantCultureIgnoreCase);
			List<string> intermediateDirectoryTokens = [];
			List<string> generatedCodeDirectoryTokens = [];
			List<VCIntelliSenseModule> sortedModules = [.. modules.OrderBy(x => x.IntermediateDirectory)];
			foreach (VCIntelliSenseModule module in sortedModules)
			{
				ProjectFile.MergeIntelliSensePreprocessorDefinitions(definitions, knownDefinitions, module.Definitions);
				ProjectFile.AddModuleBuildEnvironments(baseDirToBuildEnvironment, module.ModuleDirectories, module.UserIncludePaths, module.SystemIncludePaths);
				if (usePerFileIntelliSense)
				{
					AddModuleForceIncludes(moduleDirToForceIncludePaths, moduleDirToPchHeaderFile, primaryModuleDirs, module.ModuleDirectory, module.ModuleDirectories, module.ForceIncludeFiles, module.PrecompiledHeaderIncludeFilename);
				}
				AddTokenCandidates(intermediateDirectoryTokens, generatedCodeDirectoryTokens, module.IntermediateDirectory, module.UserIncludePaths.Concat(module.SystemIncludePaths));
			}
			foreach (VCIntelliSenseModule module in sortedModules)
			{
				ProjectFile.MergeIntelliSensePreprocessorDefinitions(definitions, knownDefinitions, module.ToolchainDefines.Definitions);
			}
			return new VCIntelliSenseData(baseDirToBuildEnvironment, moduleDirToForceIncludePaths, moduleDirToPchHeaderFile, definitions, GetMostFrequentToken(intermediateDirectoryTokens), GetMostFrequentToken(generatedCodeDirectoryTokens), []);
		}

		static string InsertPathVariables(FileReference location)
		{
			if (location.IsUnderDirectory(ProjectFileGenerator.PrimaryProjectPath))
			{
				return String.Format("$(SolutionDir){0}", MSBuildEscaping.EscapeLiteral(location.MakeRelativeTo(ProjectFileGenerator.PrimaryProjectPath)));
			}
			else
			{
				return MSBuildEscaping.EscapeLiteral(location.FullName);
			}
		}

		/// <summary>
		/// Gets highest C++ version which is used in this project
		/// </summary>
		/// <returns>C++ standard version</returns>
		public CppStandardVersion GetIntelliSenseCppVersion()
		{
			if (IntelliSenseCppVersion != CppStandardVersion.Default)
			{
				return IntelliSenseCppVersion;
			}

			CppStandardVersion version = CppStandardVersion.Default;
			foreach (ProjectConfigAndTargetCombination combination in _projectConfigAndTargetCombinations!)
			{
				if (combination.ProjectTarget != null && combination.ProjectTarget.TargetRules != null && combination.ProjectTarget.TargetRules.CppStandard > version)
				{
					version = combination.ProjectTarget.TargetRules.CppStandard;
				}
			}

			return version;
		}

		/// <summary>
		/// Gets compiler switch for specifying in AdditionalOptions in .vcxproj file for specific C++ version
		/// </summary>
		private static string GetCppStandardCompileArgument(CppStandardVersion version)
		{
			switch (version)
			{
				case CppStandardVersion.Cpp20:
					return "/std:c++20";
				case CppStandardVersion.Cpp23:
					return "/std:c++23preview";
				case CppStandardVersion.Cpp26:
				case CppStandardVersion.Latest:
					return "/std:c++latest";
				default:
					throw new BuildException($"Unsupported C++ standard type set: {version}");
			}
		}

		/// <summary>
		/// Gets the conformance switches for AdditionalOptions in the .vcxproj file
		/// </summary>
		/// <param name="target">Rules of the target</param>
		/// <returns>Space-separated compiler switches</returns>
		internal static string GetConformanceCompileArguments(TargetRules target)
		{
			// IntelliSense parses every configuration as MSVC, so the switches do not depend on the platform or the compiler of the target
			List<string> arguments = [];
			if (target.WindowsPlatform.bStrictConformanceMode)
			{
				// This define is needed to ensure that MSVC static analysis mode doesn't declare attributes that are incompatible with strict conformance mode
				arguments.Add("/DSAL_NO_ATTRIBUTE_DECLARATIONS=1");

				arguments.Add("/permissive-");
				arguments.Add("/Zc:strictStrings-"); // Have to disable strict const char* semantics due to Windows headers not being compliant.
			}
			else
			{
				arguments.Add("/Zc:hiddenFriend");
			}

			if (target.WindowsPlatform.bUpdatedCPPMacro)
			{
				arguments.Add("/Zc:__cplusplus");
			}

			if (target.WindowsPlatform.bStrictInlineConformance)
			{
				arguments.Add("/Zc:inline");
			}

			arguments.Add("/Zc:preprocessor");

			if (target.WindowsPlatform.bStrictEnumTypesConformance)
			{
				arguments.Add("/Zc:enumTypes");
			}

			if (target.WindowsPlatform.bStrictODRViolationConformance && target.WindowsPlatform.bOptimizeGlobalData)
			{
				arguments.Add("/Zc:checkGwOdr");
			}
			return String.Join(' ', arguments);
		}

		/// <summary>
		/// Gets the undefinition switches for AdditionalOptions in the .vcxproj file
		/// </summary>
		/// <param name="undefinitions">The names to undefine</param>
		/// <returns>A /U switch per name, each with a leading space, or an empty string for no names</returns>
		internal static string GetUndefinitionOptions(IReadOnlyList<string> undefinitions)
		{
			return String.Concat(undefinitions.Select(x => " /U" + MSBuildEscaping.EscapeLiteral(x)));
		}

		/// <summary>
		/// Gets compiler switch for specifying in AdditionalOptions in .vcxproj file for coroutines support
		/// </summary>
		private string GetEnableCoroutinesArgument()
		{
			if (IntelliSenseEnableCoroutines)
			{
				if (VCProjectFileGenerator.GetCompilerForIntellisense(_projectFileFormat).IsMSVC())
				{
					return "/await:strict";
				}

				return "-fcoroutines-ts";
			}

			return String.Empty;
		}

		HashSet<string>? _invalidConfigPlatformNames;
		List<ProjectConfigAndTargetCombination>? _projectConfigAndTargetCombinations;

		private void BuildProjectConfigAndTargetCombinations(List<UnrealTargetPlatform> inPlatforms, List<UnrealTargetConfiguration> inConfigurations, PlatformProjectGeneratorCollection platformProjectGenerators)
		{
			//no need to do this more than once
			if (_projectConfigAndTargetCombinations == null)
			{
				HashSet<string> projectConfigAndTargets = [];
				// Build up a list of platforms and configurations this project will support.  In this list, Unknown simply
				// means that we should use the default "stub" project platform and configuration name.

				// If this is a "stub" project, then only add a single configuration to the project
				_projectConfigAndTargetCombinations = [];
				if (IsStubProject)
				{
					ProjectConfigAndTargetCombination stubCombination = new(UnrealTargetPlatform.Parse(StubProjectPlatformName), UnrealTargetConfiguration.Unknown, StubProjectPlatformName, StubProjectConfigurationName, null, null);
					_projectConfigAndTargetCombinations.Add(stubCombination);
				}
				else
				{
					List<ProjectTarget> projectTargets = [.. ProjectTargets.OfType<ProjectTarget>()];
					foreach ((UnrealTargetConfiguration configuration, UnrealTargetPlatform platform, ProjectTarget projectTarget) in ProjectTargetMatrix.Enumerate(ProjectTargetMatrixPolicy.VCProject, inConfigurations, inPlatforms, projectTargets))
					{
						UEBuildPlatform buildPlatform = UEBuildPlatform.GetBuildPlatform(platform);

						Action<UnrealArch?> addProjectAndTargetCombination = (UnrealArch? arch) =>
						{
							PlatformProjectGenerator? platformProjectGenerator = platformProjectGenerators.GetPlatformProjectGenerator(platform, inAllowFailure: true);
							string projectPlatformName;
							string projectConfigurationName = configuration.ToString();
							bool createDistinctConfigName = false;

							VSSettings vsSettings = new(platform, configuration, _projectFileFormat, arch);

							// Check to see if this platform is supported directly by Visual Studio projects.
							if (platformProjectGenerator != null && platformProjectGenerator.HasVisualStudioSupport(vsSettings))
							{
								// Allow the platform to specify the name used in VisualStudio.
								// Note that the actual name of the platform on the Visual Studio side may be different than what
								// UnrealBuildTool calls it (e.g. "Win64" -> "x64".) GetVisualStudioPlatformName() will figure this out.
								projectPlatformName = platformProjectGenerator.GetVisualStudioPlatformName(vsSettings);

								// The project generator may require a distinct configuration name - typically when two UnrealTargetPlatforms need the same ProjectPlatformName - otherwise the properties overwrite each oter.
								if (platformProjectGenerator.RequiresDistinctVisualStudioConfigurationName(vsSettings))
								{
									createDistinctConfigName = true;
								}
							}
							else
							{
								// Visual Studio doesn't natively support this platform, so we fake it by mapping it to
								// a project configuration that has the platform name in that configuration as a suffix,
								// and then using "x64" as the actual VS platform name
								createDistinctConfigName = true;
								projectPlatformName = DefaultPlatformName;
							}

							if (createDistinctConfigName)
							{
								projectConfigurationName = String.Format("{0}{1}_{2}", platform.ToString(), arch != null ? "_" + arch.ToString() : String.Empty, configuration.ToString());
							}

							TargetType targetConfigurationType = projectTarget.TargetRules!.Type;
							if (!_makeProjectPerTarget && targetConfigurationType != TargetType.Game && targetConfigurationType != TargetType.Program)
							{
								projectConfigurationName += "_" + targetConfigurationType.ToString();
							}

							if (_projectConfigAndTargetCombinations.Any(combination => combination.ProjectPlatformName == projectPlatformName && combination.ProjectConfigurationName == projectConfigurationName))
							{
								throw new BuildException("'{0}' '{1} is already in the platform/config list. This means a platform generator is not marking that the config needs to be distinct.", projectPlatformName, projectConfigurationName);
							}

							_projectConfigAndTargetCombinations.Add(new ProjectConfigAndTargetCombination(platform, configuration, projectPlatformName, projectConfigurationName, projectTarget, arch));
						};

						UnrealArchitectures? architectures = VCProjectFileGenerator.GetPlatformArchitecturesToGenerate(buildPlatform, projectTarget);
						if (architectures == null)
						{
							addProjectAndTargetCombination(null);
						}
						else
						{
							IEnumerable<UnrealArch> archs = architectures.Architectures;
							if (buildPlatform.ArchitectureConfig.Mode == UnrealArchitectureMode.SingleTargetLinkSeparately && buildPlatform.Platform == UnrealTargetPlatform.Android)
							{
								// Order project Architectures first, as they are preferred
								archs = archs.Concat(buildPlatform.ArchitectureConfig.AllSupportedArchitectures.Architectures.Except(archs));
							}

							foreach (UnrealArch arch in archs)
							{
								addProjectAndTargetCombination(arch);
							}
						}
					}
				}

				// Create a list of platforms for the "invalid" configuration. We always require at least one of these.
				if (_projectConfigAndTargetCombinations.Count == 0)
				{
					_invalidConfigPlatformNames = [DefaultPlatformName];
				}
				else
				{
					_invalidConfigPlatformNames = [.. _projectConfigAndTargetCombinations.Select(x => x.ProjectPlatformName)];
				}
			}
		}

		/// <summary>
		/// If found writes a debug project file to disk
		/// </summary>
		/// <returns>True on success</returns>
		public override List<Tuple<ProjectFile, string>> WriteDebugProjectFiles(List<UnrealTargetPlatform> inPlatforms, List<UnrealTargetConfiguration> inConfigurations, PlatformProjectGeneratorCollection platformProjectGenerators, ILogger logger)
		{
			//string ProjectName = ProjectFilePath.GetFileNameWithoutExtension();

			List<UnrealTargetPlatform> projectPlatforms = [];
			List<Tuple<ProjectFile, string>> projectFiles = [];

			BuildProjectConfigAndTargetCombinations(inPlatforms, inConfigurations, platformProjectGenerators);

			foreach (ProjectConfigAndTargetCombination combination in _projectConfigAndTargetCombinations!)
			{
				if (combination.Platform != null && !projectPlatforms.Contains(combination.Platform.Value))
				{
					projectPlatforms.Add(combination.Platform.Value);
				}
			}

			//write out any additional project files
			if (!IsStubProject && ProjectTargets.Any(x => x.TargetRules != null && x.TargetRules.Type != TargetType.Program))
			{
				foreach (UnrealTargetPlatform platform in projectPlatforms)
				{
					PlatformProjectGenerator? projGenerator = platformProjectGenerators.GetPlatformProjectGenerator(platform, true);
					if (projGenerator != null)
					{
						//write out additional prop file
						projGenerator.WriteAdditionalPropFile();

						//write out additional project user files
						projGenerator.WriteAdditionalProjUserFile(this);

						//write out additional project files
						Tuple<ProjectFile, string>? debugProjectInfo = projGenerator.WriteAdditionalProjFile(this);
						if (debugProjectInfo != null)
						{
							projectFiles.Add(debugProjectInfo);
						}
					}
				}
			}

			return projectFiles;
		}

		private string[]? _filteredIncludeList = null;
		private string[]? _filteredPathsList = null;

		/// <summary>
		/// Gets the paths to leave out of the include paths: the excluded include paths and the excluded file paths
		/// </summary>
		/// <param name="settings">The project file settings</param>
		/// <returns>The excluded paths, trimmed and with native directory separators</returns>
		internal static string[] GetExcludedIncludePaths(VCProjectFileSettings settings) => ParseExcludedPaths($"{settings.ExcludedIncludePaths};{settings.ExcludedFilePaths}");

		/// <summary>
		/// Gets the paths to leave out of the project files
		/// </summary>
		/// <param name="settings">The project file settings</param>
		/// <returns>The excluded paths, trimmed and with native directory separators</returns>
		internal static string[] GetExcludedFilePaths(VCProjectFileSettings settings) => ParseExcludedPaths(settings.ExcludedFilePaths);

		/// <summary>
		/// Splits a semicolon-separated list of excluded paths
		/// </summary>
		/// <param name="excludedPaths">The semicolon-separated paths</param>
		/// <returns>The paths, trimmed and with native directory separators</returns>
		static string[] ParseExcludedPaths(string excludedPaths)
		{
			IEnumerable<string> cleanPaths = excludedPaths.Split(';', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries)
				.Select(p => p.Replace('/', Path.DirectorySeparatorChar));

			return [.. cleanPaths];
		}

		/// <summary>
		/// Checks whether a directory matches one of the excluded paths
		/// </summary>
		/// <param name="inPath">The directory to check</param>
		/// <param name="filteredList">The excluded paths</param>
		/// <returns>True if the directory is excluded</returns>
		internal static bool IsPathFilteredOut(DirectoryReference inPath, string[] filteredList)
		{
			if (filteredList.Length > 0)
			{
				// The user might have specified Foo, \Foo, Foo\, or \Foo\ as excludes.
				// Directory paths don't contain a trailing slash so add one to the string
				// we'll compare to our list so we can Contains and EndsWith to catch:
				// <Path>\Foo\Dir
				// <Path>\Foo
				Span<char> initial = stackalloc char[512];
				using StackStringBuilder sb = new(initial);
				sb.Append(inPath.FullName);
				sb.Append(Path.DirectorySeparatorChar);
				ReadOnlySpan<char> pathWithSeparator = sb.AsSpan();

				foreach (string entry in filteredList)
				{
					if (pathWithSeparator.Contains(entry, StringComparison.OrdinalIgnoreCase)
						|| pathWithSeparator.EndsWith(entry, StringComparison.OrdinalIgnoreCase))
					{
						return true;
					}
				}
			}

			return false;
		}

		bool IncludePathIsFilteredOut(DirectoryReference includePath)
		{
			_filteredIncludeList ??= GetExcludedIncludePaths(_settings);
			return IsPathFilteredOut(includePath, _filteredIncludeList);
		}

		bool FilePathIsFilteredOut(DirectoryReference inPath)
		{
			_filteredPathsList ??= GetExcludedFilePaths(_settings);
			return IsPathFilteredOut(inPath, _filteredPathsList);
		}

		bool TryGetBuildEnvironment(DirectoryReference baseDir, [NotNullWhen(true)] out BuildEnvironment? outBuildEnvironment)
		{
			return TryGetBuildEnvironment(BaseDirToBuildEnvironment, baseDir, out outBuildEnvironment);
		}

		/// <summary>
		/// Finds the build environment of the closest module directory of a directory
		/// </summary>
		/// <param name="baseDirToBuildEnvironment">The build environments by module directory</param>
		/// <param name="baseDir">The directory</param>
		/// <param name="outBuildEnvironment">Receives the build environment, or null</param>
		/// <returns>True if the directory or one of its parents has a build environment</returns>
		static bool TryGetBuildEnvironment(Dictionary<DirectoryReference, BuildEnvironment> baseDirToBuildEnvironment, DirectoryReference baseDir, [NotNullWhen(true)] out BuildEnvironment? outBuildEnvironment)
		{
			for (DirectoryReference? currentDir = baseDir; currentDir != null; currentDir = currentDir.ParentDirectory)
			{
				BuildEnvironment? buildEnvironment;
				if (baseDirToBuildEnvironment.TryGetValue(currentDir, out buildEnvironment))
				{
					outBuildEnvironment = buildEnvironment;
					return true;
				}
			}

			outBuildEnvironment = null;
			return false;
		}

		/// <summary>
		/// Append a list of include paths to a property list
		/// </summary>
		/// <param name="builder">String builder for the property value</param>
		/// <param name="collection">Collection of include paths</param>
		/// <param name="ignorePaths">Set of paths to ignore</param>
		void AppendIncludePaths(ref StackStringBuilder builder, IncludePathsCollection collection, HashSet<DirectoryReference> ignorePaths)
		{
			foreach (DirectoryReference includePath in collection.AbsolutePaths)
			{
				if (!ignorePaths.Contains(includePath) && !IncludePathIsFilteredOut(includePath))
				{
					if (MSBuildEscaping.LiteralNeedsEscaping(includePath.FullName))
					{
						builder.Append(MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(includePath)));
					}
					else
					{
						NormalizeProjectPath(ref builder, includePath);
					}
					builder.Append(';');
				}
			}
		}

		/// <summary>
		/// Gets the include paths of a build environment as a property value
		/// </summary>
		/// <param name="buildEnvironment">The build environment</param>
		/// <param name="ignorePaths">Set of paths to ignore</param>
		/// <returns>The user, then the system include paths, each followed by ';'</returns>
		string GetIncludeSearchPaths(BuildEnvironment buildEnvironment, HashSet<DirectoryReference> ignorePaths)
		{
			Span<char> initial = stackalloc char[32*1024];
			StackStringBuilder builder = new(initial);
			AppendIncludePaths(ref builder, buildEnvironment.UserIncludePaths, ignorePaths);
			AppendIncludePaths(ref builder, buildEnvironment.SystemIncludePaths, ignorePaths);
			string res = builder.ToString();
			builder.Dispose();
			return res;
		}

		/// <summary>
		/// Gets the precompiled header of the closest module directory of a directory in a data set
		/// </summary>
		/// <param name="data">The data set</param>
		/// <param name="directory">The directory</param>
		/// <returns>The precompiled header, or null</returns>
		static string? FindPchHeaderFile(VCIntelliSenseData data, DirectoryReference directory)
		{
			string? pchHeaderFile = null;
			for (DirectoryReference? parentDir = directory; parentDir != null; parentDir = parentDir.ParentDirectory)
			{
				if (data.ModuleDirToPchHeaderFile.TryGetValue(parentDir, out pchHeaderFile))
				{
					break;
				}
			}
			return pchHeaderFile;
		}

		/// <summary>
		/// Gets the forced includes of the closest module directory of a directory in a data set, without the excluded include paths
		/// </summary>
		/// <param name="data">The data set</param>
		/// <param name="directory">The directory</param>
		/// <returns>The semicolon-separated forced includes, or an empty string</returns>
		string FindForceIncludePaths(VCIntelliSenseData data, DirectoryReference directory)
		{
			string? forceIncludePaths = null;
			for (DirectoryReference? parentDir = directory; parentDir != null; parentDir = parentDir.ParentDirectory)
			{
				if (data.ModuleDirToForceIncludePaths.TryGetValue(parentDir, out forceIncludePaths))
				{
					break;
				}
			}

			// filter here. It's a little more graceful to do it where this info is built but easier to follow if we filter
			// things our right before they're written.
			if (!String.IsNullOrEmpty(forceIncludePaths))
			{
				IEnumerable<string> pathList = forceIncludePaths.Split([';'], StringSplitOptions.RemoveEmptyEntries);
				forceIncludePaths = String.Join(";", pathList.Where(p => !IncludePathIsFilteredOut(new DirectoryReference(MSBuildEscaping.UnescapeLiteral(p)))));
			}

			forceIncludePaths ??= String.Empty;

			return forceIncludePaths;
		}

		/// <summary>
		/// Creates a data set for each stored combination that a project configuration of this project file uses
		/// </summary>
		/// <param name="combinations">The project configurations of this project file</param>
		/// <returns>The data sets in the order of first use, each with the 'Configuration|Platform' names that use it; empty without -PerConfigurationIntelliSense or without a stored combination of this project file</returns>
		List<VCIntelliSenseData> CreateIntelliSenseSources(List<ProjectConfigAndTargetCombination> combinations)
		{
			List<VCIntelliSenseData> sources = [];
			if (!_settings.PerConfigurationIntelliSense || IsStubProject || ProjectFileGenerator.Current is not VCProjectFileGenerator generator)
			{
				return sources;
			}

			VCIntelliSenseCombination[] storedCombinations = [.. generator.IntelliSenseCombinations.Where(x => ReferenceEquals(x.ProjectFile, this))];
			Dictionary<VCIntelliSenseCombination, VCIntelliSenseData> storedCombinationToSource = new(ReferenceEqualityComparer.Instance);
			foreach (ProjectConfigAndTargetCombination combination in combinations)
			{
				if (combination.ProjectTarget == null || combination.Platform == null || combination.ProjectConfigurationAndPlatformName is not string name)
				{
					continue;
				}

				VCIntelliSenseCombination? storedCombination = FindCombination(storedCombinations, combination.ProjectTarget, combination.Platform.Value, combination.Configuration);
				if (storedCombination == null)
				{
					continue;
				}

				if (!storedCombinationToSource.TryGetValue(storedCombination, out VCIntelliSenseData? source))
				{
					source = CreateIntelliSenseData(storedCombination.Modules, _settings.UsePerFileIntellisense);
					storedCombinationToSource.Add(storedCombination, source);
					sources.Add(source);
				}
				source.ProjectConfigurationAndPlatformNames.Add(name);
			}
			return sources;
		}

		/// <summary>
		/// Gets the per-directory values of a data set with its tokens inserted
		/// </summary>
		/// <param name="source">The data set of a source, or null for the default data set</param>
		/// <param name="defaultData">The default data set</param>
		/// <param name="directories">The directories of the compiled files</param>
		/// <param name="defaultIncludeSearchPaths">The include paths of the default data set by directory, without tokens</param>
		/// <param name="defaultForceIncludePaths">The forced includes of the default data set by directory, without tokens</param>
		/// <param name="defaultPchFiles">The precompiled header of the default data set by directory, without tokens</param>
		/// <param name="sharedIncludeSearchPaths">The include paths that the project shares, which the per-directory include paths leave out</param>
		/// <returns>The per-directory values</returns>
		DirectoryValues GetDirectoryValues(VCIntelliSenseData? source, VCIntelliSenseData defaultData, IReadOnlyCollection<DirectoryReference> directories, IReadOnlyDictionary<DirectoryReference, string> defaultIncludeSearchPaths, IReadOnlyDictionary<DirectoryReference, string> defaultForceIncludePaths, IReadOnlyDictionary<DirectoryReference, string?> defaultPchFiles, HashSet<DirectoryReference> sharedIncludeSearchPaths)
		{
			VCIntelliSenseData tokenData = source ?? defaultData;
			DirectoryValues values = new(new(), new(), new());
			ConcurrentDictionary<string, string> tokenizedLists = new(StringComparer.Ordinal);
			ConcurrentDictionary<BuildEnvironment, string> environmentToIncludeSearchPaths = new();
			Parallel2.ForEach(directories, directory =>
			{
				string InsertListTokens(string value) => tokenizedLists.GetOrAdd(value, x => InsertTokensInList(x, tokenData));

				if (defaultIncludeSearchPaths.TryGetValue(directory, out string? defaultIncludeSearchPathsValue))
				{
					string? includeSearchPaths = defaultIncludeSearchPathsValue;
					if (source != null)
					{
						includeSearchPaths = TryGetBuildEnvironment(source.BaseDirToBuildEnvironment, directory, out BuildEnvironment? buildEnvironment) ? environmentToIncludeSearchPaths.GetOrAdd(buildEnvironment, x => GetIncludeSearchPaths(x, sharedIncludeSearchPaths)) : null;
					}
					values.IncludeSearchPaths[directory] = GetDirectoryValue(includeSearchPaths, defaultIncludeSearchPathsValue, InsertListTokens);
				}

				if (defaultForceIncludePaths.TryGetValue(directory, out string? defaultForceIncludePathsValue))
				{
					string forceIncludePaths = source == null ? defaultForceIncludePathsValue : FindForceIncludePaths(source, directory);
					values.ForceIncludePaths[directory] = GetDirectoryValue(source != null && forceIncludePaths.Length == 0 ? null : forceIncludePaths, defaultForceIncludePathsValue, InsertListTokens);
				}

				if (defaultPchFiles.TryGetValue(directory, out string? defaultPchFile))
				{
					values.PchFiles[directory] = GetDirectoryValue(source == null ? defaultPchFile : FindPchHeaderFile(source, directory), defaultPchFile, x => InsertTokens(x, tokenData));
				}
			});
			return values;
		}

		/// <summary>
		/// The per-directory values of one data set, with its tokens inserted
		/// </summary>
		/// <param name="IncludeSearchPaths">The include paths by directory</param>
		/// <param name="ForceIncludePaths">The forced includes by directory</param>
		/// <param name="PchFiles">The precompiled header by directory</param>
		sealed record DirectoryValues(ConcurrentDictionary<DirectoryReference, string?> IncludeSearchPaths, ConcurrentDictionary<DirectoryReference, string?> ForceIncludePaths, ConcurrentDictionary<DirectoryReference, string?> PchFiles);

		/// <summary>
		/// A per-directory property with its value for the default data set and the values of the sources that override it
		/// </summary>
		/// <param name="Name">The property name</param>
		/// <param name="Value">The value of the default data set, without tokens</param>
		/// <param name="Overrides">The index and the value with tokens of each source whose value differs</param>
		internal readonly record struct DirectoryProperty(string Name, string Value, (int Source, string Value)[] Overrides);

		/// <summary>
		/// Gets the value of a data set for a directory
		/// </summary>
		/// <param name="value">The value of the data set, or null when the data set has no value for the directory</param>
		/// <param name="defaultValue">The default value without tokens</param>
		/// <param name="insertTokens">Inserts the tokens into the value</param>
		/// <returns>The value with the tokens inserted, else the default value, else null when the default value is empty</returns>
		internal static string? GetDirectoryValue(string? value, string? defaultValue, Func<string, string> insertTokens) => value != null ? insertTokens(value) : String.IsNullOrEmpty(defaultValue) ? null : defaultValue;

		/// <summary>
		/// Gets the value of a per-directory property: its entries with each shared entry replaced by its property reference, sorted ordinally, then with the tokens inserted
		/// </summary>
		/// <param name="value">The semicolon-separated entries</param>
		/// <param name="entryToProperty">The property reference of each shared entry</param>
		/// <param name="insertTokens">Inserts the tokens into an entry</param>
		/// <param name="getSortText">Gets the text that an entry sorts by</param>
		/// <returns>The entries joined with ';'</returns>
		internal static string GetDirectoryPropertyValue(string value, IReadOnlyDictionary<string, string> entryToProperty, Func<string, string> insertTokens, Func<string, string> getSortText)
		{
			string[] pathArray = value.Split([';'], StringSplitOptions.RemoveEmptyEntries);
			for (int index = 0; index < pathArray.Length; index++)
			{
				if (entryToProperty.TryGetValue(pathArray[index], out string? propertyValue) && !String.IsNullOrEmpty(propertyValue))
				{
					pathArray[index] = propertyValue;
				}
			}
			string[] sortTexts = [.. pathArray.Select(getSortText)];
			Array.Sort(sortTexts, pathArray, StringComparer.Ordinal);
			return String.Join(";", pathArray.Select(insertTokens));
		}

		/// <summary>
		/// Adds the shared properties and the per-directory properties of a list of per-directory values
		/// </summary>
		/// <param name="properties">The per-directory properties</param>
		/// <param name="commonPropertyPrefix">The name prefix of the shared properties</param>
		/// <param name="literalCommonPropertyPrefix">The name prefix of the shared properties without tokens</param>
		/// <param name="propertyValuePrefix">The text before the value of each per-directory property</param>
		/// <param name="tokenData">The data set whose tokens the values get, or null for values without tokens</param>
		/// <param name="projectFileProperties">Receives the name and value of each property in writing order</param>
		/// <param name="tokenizedValueToCommonProperty">Receives the reference of each shared property by its value with tokens</param>
		/// <param name="valueToLiteralCommonProperty">Receives the reference of each shared property without tokens by its value</param>
		internal static void AddDirectoryProperties(IReadOnlyList<DirectoryProperty> properties, string commonPropertyPrefix, string literalCommonPropertyPrefix, string propertyValuePrefix, VCIntelliSenseData? tokenData, List<(string Name, string Value)> projectFileProperties, Dictionary<string, string> tokenizedValueToCommonProperty, Dictionary<string, string> valueToLiteralCommonProperty)
		{
			Func<string, string> insertTokens = tokenData == null ? x => x : x => InsertTokens(x, tokenData);

			// Find the common property values
			Dictionary<string, string> valueToCommonPropertyDict = new(StringComparer.Ordinal);
			{
				Dictionary<string, int> valueAndCount = [];
				HashSet<string> countedValues = new(StringComparer.Ordinal);
				foreach (string propertyValue in properties.Select(x => x.Value))
				{
					if (!String.IsNullOrEmpty(propertyValue) && countedValues.Add(propertyValue))
					{
						IEnumerable<string> pathList = propertyValue.Split([';'], StringSplitOptions.RemoveEmptyEntries);
						foreach (string path in pathList)
						{
							if (valueAndCount.TryGetValue(path, out int pathCount))
							{
								valueAndCount[path] = ++pathCount;
							}
							else
							{
								valueAndCount[path] = 1;
							}
						}
					}
				}

				List<string> commonProperties = [.. valueAndCount.Where(kvp => kvp.Value > 1).Select(kvp => kvp.Key)];
				commonProperties.Sort(StringComparer.Ordinal);

				// A literal override evaluates to the default value without tokens, so it refers to copies of the common values without tokens
				bool addLiteralCommonProperties = tokenData != null && properties.Any(property => property.Overrides.Any(x => x.Value == property.Value));
				List<(string Name, string Value)> literalCommonProperties = [];

				// Write out the common property values
				int commonPropertyValueIndex = 0;
				foreach (string? commonProperty in commonProperties)
				{
					string propertyName = commonPropertyPrefix;
					if (commonPropertyValueIndex > 0)
					{
						propertyName += "_" + commonPropertyValueIndex;
					}
					commonPropertyValueIndex++;
					valueToCommonPropertyDict.Add(commonProperty, $"$({propertyName})");
					string tokenizedCommonProperty = insertTokens(commonProperty);
					if (tokenData != null)
					{
						tokenizedValueToCommonProperty.TryAdd(tokenizedCommonProperty, $"$({propertyName})");
					}
					projectFileProperties.Add((propertyName, tokenizedCommonProperty));
					if (addLiteralCommonProperties)
					{
						string literalPropertyName = String.Concat(literalCommonPropertyPrefix, propertyName.AsSpan(commonPropertyPrefix.Length));
						valueToLiteralCommonProperty.Add(commonProperty, $"$({literalPropertyName})");
						literalCommonProperties.Add((literalPropertyName, commonProperty));
					}
				}
				projectFileProperties.AddRange(literalCommonProperties);
			}

			// Write out the updated properties
			foreach (DirectoryProperty property in properties)
			{
				projectFileProperties.Add((property.Name, propertyValuePrefix + GetDirectoryPropertyValue(property.Value, valueToCommonPropertyDict, insertTokens, x => x)));
			}
		}

		/// <summary>
		/// Adds the values of one source to the per-directory properties that it overrides
		/// </summary>
		/// <param name="group">The property group of the source</param>
		/// <param name="properties">The per-directory properties</param>
		/// <param name="source">The index of the source</param>
		/// <param name="sourceData">The data set of the source</param>
		/// <param name="propertyValuePrefix">The text before each value</param>
		/// <param name="tokenizedValueToCommonProperty">The reference of each shared property by its value with tokens</param>
		/// <param name="valueToLiteralCommonProperty">The reference of each shared property without tokens by its value</param>
		internal static void AddOverrideProperties(ProjectPropertyGroupElement group, IReadOnlyList<DirectoryProperty> properties, int source, VCIntelliSenseData sourceData, string propertyValuePrefix, IReadOnlyDictionary<string, string> tokenizedValueToCommonProperty, IReadOnlyDictionary<string, string> valueToLiteralCommonProperty)
		{
			foreach ((DirectoryProperty property, string value) in GetSourceOverrides(properties, source))
			{
				IReadOnlyDictionary<string, string> entryToProperty = value == property.Value ? valueToLiteralCommonProperty : tokenizedValueToCommonProperty;
				group.AddProperty(property.Name, propertyValuePrefix + GetDirectoryPropertyValue(value, entryToProperty, x => x, x => RemoveTokens(x, sourceData)));
			}
		}

		/// <summary>
		/// Gets the overrides of one source
		/// </summary>
		/// <param name="properties">The per-directory properties</param>
		/// <param name="source">The index of the source</param>
		/// <returns>Each property that the source overrides with the value of the source, ordered by property name</returns>
		static IEnumerable<(DirectoryProperty Property, string Value)> GetSourceOverrides(IEnumerable<DirectoryProperty> properties, int source) => properties.SelectMany(property => property.Overrides.Where(x => x.Source == source).Select(x => (Property: property, x.Value))).OrderBy(x => x.Property.Name, StringComparer.Ordinal);

		/// Implements Project interface
		[SuppressMessage("Maintainability", "CA1505:Avoid unmaintainable code", Justification = "@TODO Refactor into smaller methods")]
		public override bool WriteProjectFile(List<UnrealTargetPlatform> inPlatforms, List<UnrealTargetConfiguration> inConfigurations, PlatformProjectGeneratorCollection platformProjectGenerators, ILogger logger)
		{
			string projectName = ProjectFilePath.GetFileNameWithoutExtension();

			bool success = true;

			// Setup VC project file content
			VisualStudioUserFileSettings vcUserFileSettings = new();

			// Visual Studio doesn't require a *.vcxproj.filters file to even exist alongside the project unless
			// it actually has something of substance in it.  We'll avoid saving it out unless we need to.
			bool filtersFileIsNeeded = false;

			// Project file header. Created elements are written as <X /> when empty, so the containers that are written with a closing tag on its own line come from parsed text.
			ProjectRootElement vcProjectFile = MSBuildFile.Parse(String.Join(Environment.NewLine,
				"<?xml version=\"1.0\" encoding=\"utf-8\"?>",
				$"<Project DefaultTargets=\"Build\" ToolsVersion=\"{VCProjectFileGenerator.GetProjectFileToolVersionString(_projectFileFormat)}\" xmlns=\"{MSBuildFile.Namespace}\">",
				"  <ItemGroup>",
				"  </ItemGroup>",
				"  <ItemDefinitionGroup>",
				"  </ItemDefinitionGroup>",
				"  <ImportGroup Label=\"ExtensionTargets\">",
				"  </ImportGroup>",
				"</Project>"));
			ProjectItemGroupElement sourceItemGroup = vcProjectFile.ItemGroups.First();
			ProjectItemDefinitionGroupElement emptyItemDefinitionGroup = vcProjectFile.ItemDefinitionGroups.First();
			ProjectImportGroupElement extensionTargetsImportGroup = vcProjectFile.ImportGroups.First();
			vcProjectFile.RemoveChild(sourceItemGroup);
			vcProjectFile.RemoveChild(emptyItemDefinitionGroup);
			vcProjectFile.RemoveChild(extensionTargetsImportGroup);

			bool generateUserFileContent = platformProjectGenerators.PlatformRequiresVSUserFileGeneration(inPlatforms);
			ProjectRootElement? vcUserFile = generateUserFileContent ? ParseEmptyProjectFile(_projectFileFormat) : null;

			BuildProjectConfigAndTargetCombinations(inPlatforms, inConfigurations, platformProjectGenerators);

			ProjectItemGroupElement projectConfigurations = MSBuildFile.AppendItemGroup(vcProjectFile, "ProjectConfigurations");

			// Make a list of the platforms and configs as project-format names
			List<UnrealTargetPlatform> projectPlatforms = [];
			List<Tuple<string, UnrealTargetPlatform>> projectPlatformNameAndPlatforms = [];    // ProjectPlatformName, Platform
			List<Tuple<string, UnrealTargetConfiguration>> projectConfigurationNameAndConfigurations = [];    // ProjectConfigurationName, Configuration
			List<ProjectConfigAndTargetCombination> validProjectConfigAndTargetCombinations = [];
			Dictionary<string, HashSet<UnrealTargetPlatform>> projectPlatformNameToPlatform = [];
			foreach (ProjectConfigAndTargetCombination combination in _projectConfigAndTargetCombinations!)
			{
				if (combination.Platform == null)
				{
					continue;
				}
				if (combination.ProjectTarget != null && !ProjectTargetMatrix.IsValidPlatformAndConfiguration(combination.ProjectTarget, (UnrealTargetPlatform)combination.Platform, combination.Configuration))
				{
					continue;
				}
				if (!projectPlatforms.Contains(combination.Platform.Value))
				{
					projectPlatforms.Add(combination.Platform.Value);
				}
				if (!projectPlatformNameAndPlatforms.Any(projectPlatformNameAndPlatformTuple => projectPlatformNameAndPlatformTuple.Item1 == combination.ProjectPlatformName))
				{
					projectPlatformNameAndPlatforms.Add(Tuple.Create(combination.ProjectPlatformName, combination.Platform.Value));
				}
				if (!projectConfigurationNameAndConfigurations.Any(projectConfigurationNameAndConfigurationTuple => projectConfigurationNameAndConfigurationTuple.Item1 == combination.ProjectConfigurationName))
				{
					projectConfigurationNameAndConfigurations.Add(Tuple.Create(combination.ProjectConfigurationName, combination.Configuration));
				}

				validProjectConfigAndTargetCombinations.Add(combination);

				if (projectPlatformNameToPlatform.TryGetValue(combination.ProjectPlatformName, out HashSet<UnrealTargetPlatform>? platformList))
				{
					platformList.Add(combination.Platform.Value);
				}
				else
				{
					projectPlatformNameToPlatform.Add(combination.ProjectPlatformName, [combination.Platform.Value]);
				}
			}

			// Add the "invalid" configuration for each platform. We use this when the solution configuration does not match any project configuration.
			foreach (string invalidConfigPlatformName in _invalidConfigPlatformNames!)
			{
				ProjectItemElement projectConfiguration = MSBuildFile.AppendItem(projectConfigurations, "ProjectConfiguration", $"Invalid|{invalidConfigPlatformName}");
				projectConfiguration.AddMetadata("Configuration", "Invalid");
				projectConfiguration.AddMetadata("Platform", invalidConfigPlatformName);
			}

			// Output ALL the project's config-platform permutations (project files MUST do this)
			foreach (Tuple<string, UnrealTargetConfiguration> configurationTuple in projectConfigurationNameAndConfigurations)
			{
				string projectConfigurationName = configurationTuple.Item1;
				foreach (Tuple<string, UnrealTargetPlatform> platformTuple in projectPlatformNameAndPlatforms)
				{
					string projectPlatformName = platformTuple.Item1;
					ProjectItemElement projectConfiguration = MSBuildFile.AppendItem(projectConfigurations, "ProjectConfiguration", $"{projectConfigurationName}|{projectPlatformName}");
					projectConfiguration.AddMetadata("Configuration", projectConfigurationName);
					projectConfiguration.AddMetadata("Platform", projectPlatformName);
				}
			}

			ProjectRootElement vcFiltersFile = ParseEmptyProjectFile(_projectFileFormat);
			string vcFiltersFileContent = String.Empty;

			// Platform specific PropertyGroups, etc.
			if (!IsStubProject)
			{
				foreach (UnrealTargetPlatform platform in projectPlatforms)
				{
					PlatformProjectGenerator? projGenerator = platformProjectGenerators.GetPlatformProjectGenerator(platform, true);
					VSSettings vsSettings = new(platform, UnrealTargetConfiguration.Development, _projectFileFormat, null);
					if (projGenerator != null && projGenerator.HasVisualStudioSupport(vsSettings))
					{
						StringBuilder propertyGroups = new();
						projGenerator.GetAdditionalVisualStudioPropertyGroups(vsSettings, propertyGroups);
						MSBuildFile.AppendFragment(vcProjectFile, propertyGroups.ToString(), $"{nameof(PlatformProjectGenerator.GetAdditionalVisualStudioPropertyGroups)} of {platform}");
					}
				}
			}

			ProjectConfigAndTargetCombination? foundCombo = _projectConfigAndTargetCombinations.FirstOrDefault(combo => combo != null && combo.ProjectTarget != null && combo.ProjectTarget.TargetRules != null);
			TargetRules? defaultRules = foundCombo?.ProjectTarget?.TargetRules;
			bool isTestTarget = (defaultRules != null && defaultRules.IsTestTarget);

			// Project globals (project GUID, project type, SCC bindings, etc)
			{
				ProjectPropertyGroupElement globals = MSBuildFile.AppendPropertyGroup(vcProjectFile, label: "Globals");
				globals.AddProperty("ProjectGuid", ProjectGUID.ToString("B").ToUpperInvariant());
				globals.AddProperty("RootNamespace", MSBuildEscaping.EscapeLiteral(projectName));
				if (isTestTarget)
				{
					globals.AddProperty("IsTestTarget", "true");
				}
				if (ProjectFileGenerator.VisualStudioLinux)
				{
					globals.AddProperty("Keyword", "Linux");
					globals.AddProperty("ApplicationType", "Linux");
					globals.AddProperty("TargetLinuxPlatform", "Generic");
					globals.AddProperty("ApplicationTypeRevision", "1.0");
					globals.AddProperty("LinuxProjectType", "{D51BCBC9-82E9-4017-911E-C93873C4EA2B}");
				}
			}

			// look for additional import lines for all platforms for non stub projects
			if (!IsStubProject)
			{
				foreach (UnrealTargetPlatform platform in projectPlatforms)
				{
					VSSettings vsSettings = new(platform, UnrealTargetConfiguration.Development, _projectFileFormat, null);
					PlatformProjectGenerator? projGenerator = platformProjectGenerators.GetPlatformProjectGenerator(platform, true);
					if (projGenerator != null && projGenerator.HasVisualStudioSupport(vsSettings))
					{
						StringBuilder globalProperties = new();
						projGenerator.GetVisualStudioGlobalProperties(vsSettings, globalProperties);
						MSBuildFile.AppendFragment(vcProjectFile, globalProperties.ToString(), $"{nameof(PlatformProjectGenerator.GetVisualStudioGlobalProperties)} of {platform}");
					}
				}
			}

			// Platform generator configuration groups only depend on the platforms and configurations, so projects share them through a property sheet
			StringBuilder configurationPropertyGroups = new();

			// Write each project configuration PreDefaultProps section
			HashSet<UnrealTargetPlatform> commonPlatformsWritten = [];
			foreach (ProjectConfigAndTargetCombination combination in validProjectConfigAndTargetCombinations)
			{
				if (combination.Platform != null)
				{
					UnrealTargetPlatform targetPlatform = combination.Platform.Value;
					PlatformProjectGenerator? projGenerator = platformProjectGenerators.GetPlatformProjectGenerator(targetPlatform, true);
					if (projGenerator != null)
					{
						bool projectPlatformRequiresConfigurationName = false;
						if (projectPlatformNameToPlatform.TryGetValue(combination.ProjectPlatformName, out HashSet<UnrealTargetPlatform>? platformList))
						{
							projectPlatformRequiresConfigurationName = platformList.Count > 1;
						}

						// Properties that are common for the unique platform
						// Note that if the platform name is not unique then the common properties will be added below
						if (!projectPlatformRequiresConfigurationName && !commonPlatformsWritten.Contains(combination.Platform.Value))
						{
							StringBuilder commonPlatformToolsetString = new();
							projGenerator.GetVisualStudioPreDefaultString(targetPlatform, commonPlatformToolsetString);

							if (commonPlatformToolsetString.Length > 0)
							{
								string conditionString = "Condition=\"'$(Platform)'=='" + combination.ProjectPlatformName + "'\"";
								configurationPropertyGroups.AppendLine("  <PropertyGroup " + conditionString + " Label=\"Configuration\">");
								configurationPropertyGroups.Append(commonPlatformToolsetString);
								configurationPropertyGroups.AppendLine("  </PropertyGroup>");
							}
							commonPlatformsWritten.Add(targetPlatform);
						}

						// Properties that require the configuration and platform name
						StringBuilder platformToolsetString = new();
						if (projectPlatformRequiresConfigurationName)
						{
							projGenerator.GetVisualStudioPreDefaultString(targetPlatform, platformToolsetString);
						}

						projGenerator.GetVisualStudioPreDefaultString(targetPlatform, combination.Configuration, platformToolsetString);
						if (platformToolsetString.Length > 0)
						{
							string projectConfigurationAndPlatformName = combination.ProjectConfigurationName + "|" + combination.ProjectPlatformName;
							string conditionString = "Condition=\"'$(Configuration)|$(Platform)'=='" + projectConfigurationAndPlatformName + "'\"";
							configurationPropertyGroups.AppendLine("  <PropertyGroup " + conditionString + " Label=\"Configuration\">");
							configurationPropertyGroups.Append(platformToolsetString);
							configurationPropertyGroups.AppendLine("  </PropertyGroup>");
						}
					}
				}
			}

			// Write the per platform/config configuration info
			foreach (Tuple<string, UnrealTargetConfiguration> configurationTuple in projectConfigurationNameAndConfigurations)
			{
				string projectConfigurationName = configurationTuple.Item1;
				UnrealTargetConfiguration targetConfiguration = configurationTuple.Item2;
				foreach (Tuple<string, UnrealTargetPlatform> platformTuple in projectPlatformNameAndPlatforms)
				{
					string projectPlatformName = platformTuple.Item1;
					UnrealTargetPlatform targetPlatform = platformTuple.Item2;

					PlatformProjectGenerator? projGenerator = platformProjectGenerators.GetPlatformProjectGenerator(targetPlatform, true);
					if (projGenerator == null)
					{
						continue;
					}

					PlatformProjectGenerator.VSSettings vsSettings = new(targetPlatform, targetConfiguration, _projectFileFormat, null);
					StringBuilder platformToolsetString = new();
					projGenerator.GetVisualStudioPlatformToolsetString(vsSettings, platformToolsetString);
					string platformConfigurationType = projGenerator.GetVisualStudioPlatformConfigurationType(vsSettings);

					// if we are using the defaults set earlier then skip writing this
					if (platformConfigurationType == PlatformProjectGenerator.DefaultPlatformConfigurationType && platformToolsetString.Length == 0)
					{
						continue;
					}

					string projectConfigurationAndPlatformName = projectConfigurationName + "|" + projectPlatformName;
					string conditionString = "Condition=\"'$(Configuration)|$(Platform)'=='" + projectConfigurationAndPlatformName + "'\"";
					configurationPropertyGroups.AppendLine("  <PropertyGroup {0} Label=\"Configuration\">", conditionString);
					configurationPropertyGroups.AppendLine("    <ConfigurationType>{0}</ConfigurationType>", platformConfigurationType);

					if (platformToolsetString.Length == 0)
					{
						VCProjectFileGenerator.AppendPlatformToolsetProperty(configurationPropertyGroups, _projectFileFormat);
					}
					else
					{
						configurationPropertyGroups.Append(platformToolsetString);
					}

					configurationPropertyGroups.AppendLine("  </PropertyGroup>");
				}
			}

			if (configurationPropertyGroups.Length > 0)
			{
				string configurationPropsContent = GetConfigurationPropsContent(configurationPropertyGroups.ToString());
				string configurationPropsFileName = GetSharedPropsFileName(ConfigurationPropsPrefix, configurationPropsContent);
				FileReference configurationPropsFile = FileReference.Combine(ProjectFilePath.Directory, configurationPropsFileName);
				if (TryAddWrittenSharedPropsFile(configurationPropsFile) && !ProjectFileGenerator.WriteFileIfChanged(configurationPropsFile.FullName, configurationPropsContent, logger))
				{
					success = false;
				}
				MSBuildFile.AppendImport(vcProjectFile, configurationPropsFileName);
			}

			MSBuildFile.AppendImport(vcProjectFile, "UECommon.props");
			MSBuildFile.AppendImportGroup(vcProjectFile, "ExtensionSettings");
			MSBuildFile.AppendPropertyGroup(vcProjectFile, label: "UserMacros");

			// Merge as many include paths as possible into the shared list
			HashSet<DirectoryReference> sharedIncludeSearchPathsSet = [];

			// Build up the new include search path string
			StringBuilder sharedIncludeSearchPaths = new();
			{
				// Find out how many source files there are in each directory
				ConcurrentDictionary<DirectoryReference, int> sourceDirToCount = new();
				Parallel2.ForEach(SourceFiles.Where(sf => sf.Reference.HasExtension(".cpp")), sourceFile =>
				{
					sourceDirToCount.AddOrUpdate(sourceFile.Reference.Directory, _ => 1, (k, v) => v + 1);
				});

				// Figure out the most common include paths
				ConcurrentDictionary<DirectoryReference, int> includePathToCount = new();
				Parallel2.ForEach(sourceDirToCount, pair =>
				{
					if (TryGetBuildEnvironment(pair.Key, out BuildEnvironment? outBuildEnvironment))
					{
						foreach (DirectoryReference includePath in outBuildEnvironment.UserIncludePaths.AbsolutePaths)
						{
							includePathToCount.AddOrUpdate(includePath, _ => pair.Value, (k, v) => v + pair.Value);
						}
						foreach (DirectoryReference includePath in outBuildEnvironment.SystemIncludePaths.AbsolutePaths)
						{
							includePathToCount.AddOrUpdate(includePath, _ => pair.Value, (k, v) => v + pair.Value);
						}
						return;
					}
				});

				// Append the most common include paths to the search list.
				if (_settings.MaxSharedIncludePaths > 0)
				{
					foreach (DirectoryReference includePath in includePathToCount.OrderByDescending(x => x.Value).ThenBy(x => x.Key).Select(x => x.Key))
					{
						string relativePath = MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(includePath));
						if (sharedIncludeSearchPaths.Length + relativePath.Length >= _settings.MaxSharedIncludePaths)
						{
							break;
						}

						if (!IncludePathIsFilteredOut(includePath))
						{
							sharedIncludeSearchPathsSet.Add(includePath);
							sharedIncludeSearchPaths.AppendFormat("{0};", relativePath);
						}
					}
				}
			}

			List<VCIntelliSenseData> sources = CreateIntelliSenseSources(_projectConfigAndTargetCombinations);
			VCIntelliSenseData defaultData = new(BaseDirToBuildEnvironment, _moduleDirToForceIncludePaths, _moduleDirToPchHeaderFile, IntelliSensePreprocessorDefinitions, sources.Count > 0 ? GetMostFrequentToken(_intermediateDirectoryTokens) : null, sources.Count > 0 ? GetMostFrequentToken(_generatedCodeDirectoryTokens) : null, []);

			// Gather source folder and file info
			ConcurrentBag<AliasedFile> localAliasedFiles = [.. AliasedFiles];
			ConcurrentDictionary<DirectoryReference, string?> directoryToPchFile = new();
			ConcurrentDictionary<DirectoryReference, string> directoryToForceIncludePaths = new();
			ConcurrentDictionary<DirectoryReference, string> directoryToIncludeSearchPaths = new();
			{
				Parallel2.ForEach(SourceFiles, curFile =>
				{
					// get the filetype as represented to Visual Studio
					VCFileType fileType = GetVCFileType(curFile.Reference.FullName);

					DirectoryReference fileSystemPathDir = curFile.Reference.Directory;

					// if the filetype is an include and its path is filtered out, skip it entirely (should we do this for any type of
					// file? Possibly, but not today due to potential fallout)
					if (CanVCFileTypeBeIncluded(fileType) && IncludePathIsFilteredOut(fileSystemPathDir))
					{
						return;
					}

					// Allow filtering of any type of file
					if (FilePathIsFilteredOut(fileSystemPathDir))
					{
						return;
					}

					// We want all source file and directory paths in the project files to be relative to the project file's
					// location on the disk.  Convert the path to be relative to the project file directory
					string projectRelativeSourceFile = curFile.Reference.MakeRelativeTo(ProjectFilePath.Directory);

					// By default, files will appear relative to the project file in the solution.  This is kind of the normal Visual
					// Studio way to do things, but because our generated project files are emitted to intermediate folders, if we always
					// did this it would yield really ugly paths int he solution explorer
					string filterRelativeSourceDirectory;
					if (curFile.BaseFolder == null)
					{
						filterRelativeSourceDirectory = projectRelativeSourceFile;
					}
					else
					{
						filterRelativeSourceDirectory = curFile.Reference.MakeRelativeTo(curFile.BaseFolder);
					}

					// Manually remove the filename for the filter. We run through this code path a lot, so just do it manually.
					int lastSeparatorIdx = filterRelativeSourceDirectory.LastIndexOf(Path.DirectorySeparatorChar);
					if (lastSeparatorIdx == -1)
					{
						filterRelativeSourceDirectory = "";
					}
					else
					{
						filterRelativeSourceDirectory = filterRelativeSourceDirectory.Substring(0, lastSeparatorIdx);
					}

					AliasedFile localAliasedFile = new(curFile.Reference, projectRelativeSourceFile, filterRelativeSourceDirectory);
					localAliasedFiles.Add(localAliasedFile);

					if (!CanVCFileTypeBeCompiled(fileType))
					{
						return;
					}

					DirectoryReference directory = localAliasedFile.Location.Directory;

					// Find the PCH file
					directoryToPchFile.GetOrAdd(directory, _ => FindPchHeaderFile(defaultData, directory));

					// Find the force-included headers
					directoryToForceIncludePaths.GetOrAdd(directory, _ => FindForceIncludePaths(defaultData, directory));

					if (TryGetBuildEnvironment(defaultData.BaseDirToBuildEnvironment, directory, out BuildEnvironment? buildEnvironment))
					{
						directoryToIncludeSearchPaths.GetOrAdd(directory, _ => GetIncludeSearchPaths(buildEnvironment, sharedIncludeSearchPathsSet));
					}
				});
			}

			// The collapse below clears the per-directory maps of the values it collapses
			DirectoryReference[] compiledDirectories = sources.Count > 0 ? [.. directoryToPchFile.Keys] : [];

			// Check to see if all the source settings are the same
			string commonForcedIncludes = String.Empty;
			string commonAdditionalOptions = String.Empty;
			{
				if (!directoryToForceIncludePaths.IsEmpty)
				{
					string forceIncludePathToCheck = directoryToForceIncludePaths.Values.First();
					if (directoryToForceIncludePaths.Values.All(x => x == forceIncludePathToCheck))
					{
						commonForcedIncludes = forceIncludePathToCheck;
						directoryToForceIncludePaths.Clear();
					}
				}

				if (!directoryToPchFile.IsEmpty)
				{
					string? pchFileToCheck = directoryToPchFile.Values.FirstOrDefault();
					if (directoryToPchFile.Values.All(x => x == pchFileToCheck))
					{
						if (!String.IsNullOrEmpty(pchFileToCheck))
						{
							commonAdditionalOptions = $"/Yu\"{pchFileToCheck}\"";
						}
						directoryToPchFile.Clear();
					}
				}
			}

			// The values of each source for the directories of the compiled files
			DirectoryValues? defaultValues = null;
			DirectoryValues[] sourceValues = [];
			if (sources.Count > 0)
			{
				defaultValues = GetDirectoryValues(null, defaultData, compiledDirectories, directoryToIncludeSearchPaths, directoryToForceIncludePaths, directoryToPchFile, sharedIncludeSearchPathsSet);
				sourceValues = [.. sources.Select(source => GetDirectoryValues(source, defaultData, compiledDirectories, directoryToIncludeSearchPaths, directoryToForceIncludePaths, directoryToPchFile, sharedIncludeSearchPathsSet))];
			}

			string defaultDefinitions = GetDefinitionsText(defaultData.PreprocessorDefinitions);

			string undefinitionOptions = GetUndefinitionOptions(IntelliSensePreprocessorUndefinitions);
			Func<TargetRules?, string> getAdditionalOptionsString = (TargetRules? targetRules) =>
			{
				return String.Format("{0} {1}{2}{3}{4}", GetCppStandardCompileArgument(GetIntelliSenseCppVersion()),
					GetEnableCoroutinesArgument(),
					targetRules != null ? (" " + GetConformanceCompileArguments(targetRules)) : String.Empty,
					commonAdditionalOptions.Length > 0 ? (" " + commonAdditionalOptions) : String.Empty,
					undefinitionOptions);
			};

			string defaultAdditionalOptions = getAdditionalOptionsString(defaultRules);

			// The token values and the definitions come before every property that refers to them
			if (sources.Count > 0)
			{
				AppendTokenGroup(vcProjectFile, null, defaultData.IntermediateDirectoryToken, defaultData.GeneratedCodeDirectoryToken, defaultDefinitions);
				foreach (VCIntelliSenseData source in sources)
				{
					string? intermediateDirectoryToken = source.IntermediateDirectoryToken == defaultData.IntermediateDirectoryToken ? null : source.IntermediateDirectoryToken;
					string? generatedCodeDirectoryToken = source.GeneratedCodeDirectoryToken == defaultData.GeneratedCodeDirectoryToken ? null : source.GeneratedCodeDirectoryToken;
					string sourceDefinitions = GetDefinitionsText(source.PreprocessorDefinitions);
					AppendTokenGroup(vcProjectFile, GetConfigurationCondition(source.ProjectConfigurationAndPlatformNames), intermediateDirectoryToken, generatedCodeDirectoryToken, sourceDefinitions == defaultDefinitions ? null : sourceDefinitions);
				}
			}

			// Write common IntelliSense info
			{
				// @todo projectfiles: Currently we are storing defines/include paths for ALL configurations rather than using ConditionString and storing
				//      this data uniquely for each target configuration.  IntelliSense may behave better if we did that, but it will result in a LOT more
				//      data being stored into the project file, and might make the IDE perform worse when switching configurations!
				ProjectPropertyGroupElement intelliSenseProperties = MSBuildFile.AppendPropertyGroup(vcProjectFile);
				intelliSenseProperties.AddProperty("NMakePreprocessorDefinitions", "$(NMakePreprocessorDefinitions)" + (sources.Count > 0 ? $"$({DefinitionsPropertyName})" : defaultDefinitions));
				// Each path ends with ';'.
				intelliSenseProperties.AddProperty("UEModuleIncludePaths", sharedIncludeSearchPaths.ToString());
				// NOTE: Setting the IncludePath property rather than NMakeIncludeSearchPath results in significantly less
				// memory usage, because NMakeIncludeSearchPath metadata is duplicated to each output item. Functionality should be identical for
				// intellisense results.
				intelliSenseProperties.AddProperty("IncludePath", "$(IncludePath);$(UEModuleIncludePaths)$(DefaultSystemIncludePaths);");
				intelliSenseProperties.AddProperty("NMakeForcedIncludes", "$(NMakeForcedIncludes)" + (commonForcedIncludes.Length > 0 ? ";" + commonForcedIncludes : ""));
				intelliSenseProperties.AddProperty("NMakeAssemblySearchPath", "$(NMakeAssemblySearchPath)");
				intelliSenseProperties.AddProperty("AdditionalOptions", defaultAdditionalOptions);
			}

			CombinationFacts?[] combinationFacts = new CombinationFacts?[_projectConfigAndTargetCombinations.Count];
			if (!IsStubProject)
			{
				Parallel2.For(0, _projectConfigAndTargetCombinations.Count, index =>
				{
					combinationFacts[index] = CreateCombinationFacts(_projectConfigAndTargetCombinations[index]);
				});
			}

			// Write configuration properties
			for (int index = 0; index < _projectConfigAndTargetCombinations.Count; index++)
			{
				TargetRules? targetRules = GetCombinationRules(combinationFacts[index]);
				if (targetRules != null)
				{
					AppendAdditionalOptionsOverride(vcProjectFile, _projectConfigAndTargetCombinations[index].ProjectConfigurationAndPlatformName, getAdditionalOptionsString(targetRules), defaultAdditionalOptions);
				}
			}

			// Write each configuration
			{
				ProjectRootElement[] tmpVCProjectFiles = new ProjectRootElement[_projectConfigAndTargetCombinations.Count];
				ProjectRootElement?[] tmpVCUserFiles = new ProjectRootElement?[_projectConfigAndTargetCombinations.Count];
				NMakeCommandLineKind[] commandLineKinds = new NMakeCommandLineKind[_projectConfigAndTargetCombinations.Count];

				// Visual Studio Linux command lines reference the NMake command lines in each configuration group, so they stay literal
				NMakeCommandLineKind derivedCommandLineKind = NMakeCommandLineKind.Literal;
				if (!IsStubProject && !ProjectFileGenerator.VisualStudioLinux && _settings.ShareNMakeCommandLines)
				{
					derivedCommandLineKind = GetSharedNMakeCommandLineKind(combinationFacts.Select(GetCombinationRules).Select(rules => rules == null ? NMakeCommandLineKind.Literal : rules.IsTestTarget ? NMakeCommandLineKind.Test : NMakeCommandLineKind.Standard));
				}

				Parallel2.For(0, _projectConfigAndTargetCombinations.Count, index =>
				{
					tmpVCProjectFiles[index] = MSBuildFile.Create();
					tmpVCUserFiles[index] = generateUserFileContent ? MSBuildFile.Create() : null;

					commandLineKinds[index] = WriteConfiguration(projectName, _projectConfigAndTargetCombinations[index], combinationFacts[index], derivedCommandLineKind, tmpVCProjectFiles[index], platformProjectGenerators, tmpVCUserFiles[index], generateUserFileContent ? vcUserFileSettings : null);
				});

				for (int index = 0; index < _projectConfigAndTargetCombinations.Count; index++)
				{
					MSBuildFile.AppendCopies(vcProjectFile, tmpVCProjectFiles[index]);

					if (vcUserFile != null && tmpVCUserFiles[index] is ProjectRootElement tmpVCUserFile)
					{
						MSBuildFile.AppendCopies(vcUserFile, tmpVCUserFile);
					}
				}

				if (derivedCommandLineKind != NMakeCommandLineKind.Literal && commandLineKinds.Contains(derivedCommandLineKind))
				{
					MSBuildFile.AppendImport(vcProjectFile, VCProjectFileGenerator.GetNMakeCommandLinesPropsFileName(derivedCommandLineKind));
				}
			}

			{
				// Collapse common values. The directories are mapped to properties first, so that the source items can be written while the property values are computed.
				ProjectPropertyGroupElement? commonPropertyGroup = null;
				List<DirectoryProperty> includeSearchPathValues;
				List<DirectoryProperty> forceIncludePathValues;
				List<DirectoryProperty> pchFileValues = [];
				List<(string Name, string Value)> includeSearchPathProperties = [];
				List<(string Name, string Value)> forceIncludePathProperties = [];
				List<(string Name, string Value)> additionalOptionsProperties = [];
				Dictionary<string, string> tokenizedIncludeSearchPathToCommonProperty = new(StringComparer.Ordinal);
				Dictionary<string, string> tokenizedForceIncludePathToCommonProperty = new(StringComparer.Ordinal);
				Dictionary<string, string> includeSearchPathToLiteralCommonProperty = new(StringComparer.Ordinal);
				Dictionary<string, string> forceIncludePathToLiteralCommonProperty = new(StringComparer.Ordinal);
				ProjectPropertyGroupElement?[] overrideGroups = new ProjectPropertyGroupElement?[sources.Count];
				{
					// A directory gets its own property when a source overrides it with another value than the other directories of the same default value
					Dictionary<string, int> overrideValueIds = new(StringComparer.Ordinal);
					(int Source, string Value)[] GetOverrides(DirectoryReference directory, Func<DirectoryValues, ConcurrentDictionary<DirectoryReference, string?>> getValues)
					{
						if (defaultValues == null)
						{
							return [];
						}
						string? defaultValue = getValues(defaultValues).GetValueOrDefault(directory);
						List<(int Source, string Value)> overrides = [];
						for (int index = 0; index < sourceValues.Length; index++)
						{
							if (getValues(sourceValues[index]).GetValueOrDefault(directory) is string value && !String.Equals(value, defaultValue, StringComparison.Ordinal))
							{
								overrides.Add((index, value));
							}
						}
						return [.. overrides];
					}
					int GetOverrideValueId(string value)
					{
						if (!overrideValueIds.TryGetValue(value, out int id))
						{
							id = overrideValueIds.Count;
							overrideValueIds.Add(value, id);
						}
						return id;
					}
					string GetOverridesKey((int Source, string Value)[] overrides) => String.Join(';', overrides.Select(x => $"{x.Source}:{GetOverrideValueId(x.Value)}"));

					List<DirectoryProperty> MapProperties(IDictionary<DirectoryReference, string> directoryToStringDict, string propertyNamePrefix, Func<DirectoryValues, ConcurrentDictionary<DirectoryReference, string?>> getValues)
					{
						Dictionary<(string Value, string Overrides), string> updatedValues = [];
						List<DirectoryProperty> properties = [];
						List<KeyValuePair<DirectoryReference, string>> kvpList = [.. directoryToStringDict];
						kvpList.SortBy(kvp => kvp.Key);

						// Map each directory to a property
						{
							int propertyIndex = 0;

							StringBuilder propertyNameBuilder = new(propertyNamePrefix);
							int propertyNameBuilderLength = propertyNameBuilder.Length;
							string nextPropertyName = propertyNameBuilder.ToString();

							foreach (KeyValuePair<DirectoryReference, string> directoryKVP in kvpList)
							{
								string? value = directoryKVP.Value;
								if (String.IsNullOrEmpty(value))
								{
									continue;
								}

								(int Source, string Value)[] overrides = GetOverrides(directoryKVP.Key, getValues);
								(string, string) key = (value, GetOverridesKey(overrides));
								if (updatedValues.TryAdd(key, nextPropertyName))
								{
									string propertyName = nextPropertyName;
									propertyNameBuilder.Append('_').Append(++propertyIndex);
									nextPropertyName = propertyNameBuilder.ToString();
									propertyNameBuilder.Length = propertyNameBuilderLength;
									properties.Add(new DirectoryProperty(propertyName, value, overrides));
									directoryToStringDict[directoryKVP.Key] = propertyName;
								}
								else
								{
									directoryToStringDict[directoryKVP.Key] = updatedValues[key];
								}
							}
						}

						return properties;
					}

					// Use short names on these because there are _a ton_ of them in the big projects. the vcxproj of our biggest project went from 70mb to 31mb

					//AdditionalIncludeDirectories
					includeSearchPathValues = MapProperties(directoryToIncludeSearchPaths, IncludeSearchPathsPropertyName, x => x.IncludeSearchPaths);

					//ForcedIncludeFiles
					forceIncludePathValues = MapProperties(directoryToForceIncludePaths, ForceIncludePathsPropertyName, x => x.ForceIncludePaths);

					// AdditionalOptions
					{
						int valueIndex = 0;
						Dictionary<(string Value, string Overrides), string> updatedValues = [];
						List<KeyValuePair<DirectoryReference, string?>> kvpList = [.. directoryToPchFile];
						kvpList.SortBy(kvp => kvp.Key);

						StringBuilder propertyNameBuilder = new(PrecompiledHeaderOptionsPropertyName);
						int propertyNameBuilderLength = propertyNameBuilder.Length;
						string nextPropertyName = propertyNameBuilder.ToString();

						foreach (KeyValuePair<DirectoryReference, string?> directoryKVP in kvpList)
						{
							string? value = directoryKVP.Value;
							if (String.IsNullOrEmpty(value))
							{
								continue;
							}
							(int Source, string Value)[] overrides = GetOverrides(directoryKVP.Key, x => x.PchFiles);
							(string, string) key = (value, GetOverridesKey(overrides));
							if (updatedValues.TryAdd(key, nextPropertyName))
							{
								string propertyName = nextPropertyName;
								propertyNameBuilder.Append('_').Append(++valueIndex);
								nextPropertyName = propertyNameBuilder.ToString();
								propertyNameBuilder.Length = propertyNameBuilderLength;

								additionalOptionsProperties.Add((propertyName, $"$(AdditionalOptions) /Yu\"{InsertTokens(value, defaultData)}\""));
								pchFileValues.Add(new DirectoryProperty(propertyName, value, overrides));
								directoryToPchFile[directoryKVP.Key] = propertyName;
							}
							else
							{
								directoryToPchFile[directoryKVP.Key] = updatedValues[key];
							}
						}
					}

					// Appended here so that it stays before the source items; its properties are added after the parallel section
					if (includeSearchPathValues.Count > 0 || forceIncludePathValues.Count > 0 || additionalOptionsProperties.Count > 0)
					{
						commonPropertyGroup = MSBuildFile.AppendPropertyGroup(vcProjectFile);
					}

					// The groups of the sources that override per-directory properties follow the common group, so their values replace the common values
					for (int index = 0; index < sources.Count; index++)
					{
						if (includeSearchPathValues.Concat(forceIncludePathValues).Concat(pchFileValues).Any(property => property.Overrides.Any(x => x.Source == index)))
						{
							commonPropertyGroup ??= MSBuildFile.AppendPropertyGroup(vcProjectFile);
							overrideGroups[index] = MSBuildFile.AppendPropertyGroup(vcProjectFile, GetConfigurationCondition(sources[index].ProjectConfigurationAndPlatformNames));
						}
					}
				}

				ProjectItemGroupElement filtersItemGroup = MSBuildFile.AppendItemGroup(vcFiltersFile);

				vcProjectFile.AppendChild(sourceItemGroup);

				// Add all file directories to the filters file as solution filters
				HashSet<string> filterDirectories = [];

				AliasedFile[] localAliasedFilesArray = [.. localAliasedFiles];
				Array.Sort(localAliasedFilesArray);

				// While the property values are computed, only the source items use the project file and only the filter items use the filters file
				Parallel2.For(0, 3, index =>
				{
					if (index == 0)
					{
						VCIntelliSenseData? tokenData = sources.Count > 0 ? defaultData : null;
						AddDirectoryProperties(includeSearchPathValues, CommonIncludeSearchPathsPropertyName, LiteralCommonIncludeSearchPathsPropertyName, "$(NMakeIncludeSearchPath);", tokenData, includeSearchPathProperties, tokenizedIncludeSearchPathToCommonProperty, includeSearchPathToLiteralCommonProperty);
						AddDirectoryProperties(forceIncludePathValues, CommonForceIncludePathsPropertyName, LiteralCommonForceIncludePathsPropertyName, String.Empty, tokenData, forceIncludePathProperties, tokenizedForceIncludePathToCommonProperty, forceIncludePathToLiteralCommonProperty);
					}
					else if (index == 1)
					{
						WriteSourceItems();
					}
					else
					{
						WriteFilterItems();
					}
				});

				if (commonPropertyGroup != null)
				{
					foreach ((string name, string value) in includeSearchPathProperties.Concat(forceIncludePathProperties).Concat(additionalOptionsProperties))
					{
						commonPropertyGroup.AddProperty(name, value);
					}
				}

				for (int index = 0; index < sources.Count; index++)
				{
					if (overrideGroups[index] is ProjectPropertyGroupElement overrideGroup)
					{
						AddOverrideProperties(overrideGroup, includeSearchPathValues, index, sources[index], "$(NMakeIncludeSearchPath);", tokenizedIncludeSearchPathToCommonProperty, includeSearchPathToLiteralCommonProperty);
						AddOverrideProperties(overrideGroup, forceIncludePathValues, index, sources[index], String.Empty, tokenizedForceIncludePathToCommonProperty, forceIncludePathToLiteralCommonProperty);
						foreach ((DirectoryProperty property, string pchFile) in GetSourceOverrides(pchFileValues, index))
						{
							overrideGroup.AddProperty(property.Name, $"$(AdditionalOptions) /Yu\"{pchFile}\"");
						}
					}
				}

				void WriteFilterItems()
				{
					foreach (AliasedFile aliasedFile in localAliasedFilesArray)
					{
						// No need to add the root directory relative to the project (it would just be an empty string!)
						bool hasProjectPath = !String.IsNullOrWhiteSpace(aliasedFile.ProjectPath);
						if (hasProjectPath)
						{
							filtersFileIsNeeded = EnsureFilterPathExists(aliasedFile.ProjectPath, filtersItemGroup, filterDirectories);
						}

						ProjectItemElement filterItem = MSBuildFile.AppendItem(filtersItemGroup, GetVCFileTypeString(GetVCFileType(aliasedFile.FileSystemPath)), MSBuildEscaping.EscapeLiteral(aliasedFile.FileSystemPath));
						if (hasProjectPath)
						{
							filterItem.AddMetadata("Filter", Utils.CleanDirectorySeparators(MSBuildEscaping.EscapeLiteral(aliasedFile.ProjectPath)), true);
							filtersFileIsNeeded = true;
						}
					}

					if (filtersFileIsNeeded)
					{
						vcFiltersFileContent = MSBuildFile.Save(vcFiltersFile);
					}
				}

				void WriteSourceItems()
				{
					foreach (AliasedFile aliasedFile in localAliasedFilesArray)
					{
						// Get the filetype as represented to Visual Studio
						VCFileType fileType = GetVCFileType(aliasedFile.FileSystemPath);
						string vcFileType = GetVCFileTypeString(fileType);

						ProjectItemElement sourceItem = MSBuildFile.AppendItem(sourceItemGroup, vcFileType, MSBuildEscaping.EscapeLiteral(aliasedFile.FileSystemPath));
						if (CanVCFileTypeBeCompiled(fileType))
						{
							DirectoryReference directory = aliasedFile.Location.Directory;

							// Find the include search paths
							if (TryGetBuildEnvironment(directory, out BuildEnvironment? buildEnvironment))
							{
								if (directoryToIncludeSearchPaths.TryGetValue(directory, out string? directoryToIncludeSearchPathValue) && !String.IsNullOrEmpty(directoryToIncludeSearchPathValue))
								{
									sourceItem.AddMetadata("AdditionalIncludeDirectories", $"$({directoryToIncludeSearchPathValue})", true);
								}

								if (directoryToForceIncludePaths.TryGetValue(directory, out string? directoryToForceIncludePathValue) && !String.IsNullOrEmpty(directoryToForceIncludePathValue))
								{
									sourceItem.AddMetadata("ForcedIncludeFiles", $"$({directoryToForceIncludePathValue})", true);
								}

								if (!directoryToPchFile.IsEmpty)
								{
									string? pchHeaderFile = directoryToPchFile[directory];
									if (pchHeaderFile != null && _projectFileFormat >= VCProjectFileFormat.VisualStudio2022)
									{
										sourceItem.AddMetadata("AdditionalOptions", $"$({directoryToPchFile[directory]})", true);
									}
								}
							}
						}
					}
				}
			}

			// For Installed engine builds, include engine source in the source search paths if it exists. We never build it locally, so the debugger can't find it.
			if (Unreal.IsEngineInstalled() && !IsStubProject)
			{
				StringBuilder sourcePath = new();
				foreach (string directoryName in Directory.EnumerateDirectories(Unreal.EngineSourceDirectory.FullName, "*", SearchOption.AllDirectories))
				{
					if (Directory.EnumerateFiles(directoryName, "*.cpp").Any())
					{
						sourcePath.Append(MSBuildEscaping.EscapeLiteral(directoryName));
						sourcePath.Append(';');
					}
				}
				MSBuildFile.AppendPropertyGroup(vcProjectFile).AddProperty("SourcePath", sourcePath.ToString());
			}

			// The output manifest must come before the Cpp.targets file
			if (!IsStubProject)
			{
				foreach (UnrealTargetPlatform platform in projectPlatforms)
				{
					VSSettings vsSettings = new(platform, UnrealTargetConfiguration.Development, _projectFileFormat, null);
					PlatformProjectGenerator? projGenerator = platformProjectGenerators.GetPlatformProjectGenerator(platform, true);
					if (projGenerator != null && projGenerator.HasVisualStudioSupport(vsSettings))
					{
						// @todo projectfiles: Serious hacks here because we are trying to emit one-time platform-specific sections that need information
						//    about a target type, but the project file may contain many types of targets!  Some of this logic will need to move into
						//    the per-target configuration writing code.
						TargetType hackTargetType = TargetType.Game;
						FileReference? hackTargetFilePath = null;
						foreach (ProjectConfigAndTargetCombination combination in _projectConfigAndTargetCombinations)
						{
							if (combination.Platform == platform &&
								combination.ProjectTarget!.TargetRules != null &&
								combination.ProjectTarget.TargetRules.Type == hackTargetType)
							{
								hackTargetFilePath = combination.ProjectTarget.TargetFilePath;// ProjectConfigAndTargetCombinations[0].ProjectTarget.TargetFilePath;
								break;
							}
						}

						if (hackTargetFilePath != null)
						{
							MSBuildFile.AppendFragment(vcProjectFile, projGenerator.GetVisualStudioOutputManifestSection(vsSettings, hackTargetType, hackTargetFilePath, ProjectFilePath), $"{nameof(PlatformProjectGenerator.GetVisualStudioOutputManifestSection)} of {platform}");
						}
					}
				}
			}

			vcProjectFile.AppendChild(emptyItemDefinitionGroup);
			MSBuildFile.AppendImport(vcProjectFile, "$(VCTargetsPath)\\Microsoft.Cpp.targets");
			// Make sure CleanDependsOn is defined empty so the CppClean task isn't run when cleaning targets (use makefile instead)
			ProjectPropertyGroupElement cleanProperties = MSBuildFile.AppendPropertyGroup(vcProjectFile);
			cleanProperties.AddProperty("CleanDependsOn", " $(CleanDependsOn); ");
			cleanProperties.AddProperty("CppCleanDependsOn", String.Empty);

			FileReference[] vsTestRunSettingsFiles = [.. ProjectTargets.Select(target => target.TargetRules?.VSTestRunSettingsFile)
				.Where(file => file != null).Select(file => file!).Distinct()];
			if (vsTestRunSettingsFiles.Length == 1)
			{
				string runSettingsRelativePath = vsTestRunSettingsFiles[0].MakeRelativeTo(ProjectFilePath.Directory);
				MSBuildFile.AppendPropertyGroup(vcProjectFile).AddProperty("RunSettingsFilePath", $"$(ProjectDir){MSBuildEscaping.EscapeLiteral(runSettingsRelativePath)}");
			}
			else if (vsTestRunSettingsFiles.Length > 1)
			{
				string files = String.Join(", ", vsTestRunSettingsFiles.Select(file => file!.FullName));
				logger.LogWarning("Inconsistent VSTest run settings files for project '{ProjectFilePath}': {Files}", ProjectFilePath, files);
			}

			if (!IsStubProject)
			{
				foreach (UnrealTargetPlatform platform in projectPlatforms)
				{
					PlatformProjectGenerator? projGenerator = platformProjectGenerators.GetPlatformProjectGenerator(platform, true);
					VSSettings vsSettings = new(platform, UnrealTargetConfiguration.Development, _projectFileFormat, null);
					if (projGenerator != null && projGenerator.HasVisualStudioSupport(vsSettings))
					{
						StringBuilder targetOverrides = new();
						projGenerator.GetVisualStudioTargetOverrides(vsSettings, targetOverrides);
						MSBuildFile.AppendFragment(vcProjectFile, targetOverrides.ToString(), $"{nameof(PlatformProjectGenerator.GetVisualStudioTargetOverrides)} of {platform}");
					}
				}
			}
			vcProjectFile.AppendChild(extensionTargetsImportGroup);

			WriteTargets(projectPlatforms, platformProjectGenerators, vcProjectFile);

			// Save the project file
			if (success)
			{
				success = ProjectFileGenerator.WriteFileIfChanged(ProjectFilePath.FullName, MSBuildFile.Save(vcProjectFile), logger);
			}

			// Save the filters file
			if (success)
			{
				// Create a path to the project file's filters file
				string vcFiltersFilePath = ProjectFilePath.FullName + ".filters";
				if (filtersFileIsNeeded)
				{
					success = ProjectFileGenerator.WriteFileIfChanged(vcFiltersFilePath, vcFiltersFileContent, logger);
				}
				else
				{
					logger.LogDebug("Deleting Visual C++ filters file which is no longer needed: {File}", vcFiltersFilePath);

					// Delete the filters file, if one exists.  We no longer need it
					try
					{
						File.Delete(vcFiltersFilePath);
					}
					catch (Exception)
					{
						logger.LogInformation("Error deleting filters file (file may not be writable): {File}", vcFiltersFilePath);
					}
				}
			}

			// Save the user file, if required
			if (vcUserFile != null)
			{
				string vcUserFileContent = MSBuildFile.Save(vcUserFile);
				// Create a path to the project file's user file
				string vcUserFilePath = ProjectFilePath.FullName + ".user";
				// Never overwrite the existing user path as it will cause them to lose their settings
				if (ProjectFileGenerator.ForceUpdateAllFiles || File.Exists(vcUserFilePath) == false)
				{
					success = ProjectFileGenerator.WriteFileIfChanged(vcUserFilePath, vcUserFileContent, logger);
				}
				else
				{
					success = PatchVCUserFile(vcUserFilePath, vcUserFileContent, vcUserFileSettings, logger);
				}
			}

			return success;
		}

		/// <summary>
		/// Patches the properties that the platform project generators registered in an existing .vcxproj.user file, and keeps the rest of the file
		/// </summary>
		/// <param name="fileName">Path of the existing file</param>
		/// <param name="newFileContents">The generated text of the file</param>
		/// <param name="userFileSettings">The properties to patch</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>False if the root elements of the two texts are in different namespaces, otherwise true</returns>
		/// <exception cref="BuildException">A text is not a valid MSBuild file, or the file cannot be written</exception>
		internal static bool PatchVCUserFile(string fileName, string newFileContents, VisualStudioUserFileSettings userFileSettings, ILogger logger)
		{
			// Before we start, see if any relevant property is present in the new contents.
			if (userFileSettings.PropertiesToPatch.Any(newFileContents.Contains) == false)
			{
				return true;
			}

			string currentFileContents;
			string currentNamespace;
			try
			{
				currentFileContents = ReadXmlFile(fileName);
				currentNamespace = ReadRootNamespace(currentFileContents);
			}
			catch (Exception ex)
			{
				throw LogBuildException(logger, ex, String.Format("Error while trying to parse XML file {0}.", fileName));
			}

			string newNamespace;
			try
			{
				newNamespace = ReadRootNamespace(newFileContents);
			}
			catch (Exception ex)
			{
				throw LogBuildException(logger, ex, String.Format("Error while trying to parse XML new data for file {0} ('{1}').", fileName, newFileContents));
			}

			// Skip patching if namespaces don't match (should never be the case?)
			if (newNamespace != currentNamespace)
			{
				return false;
			}

			ProjectRootElement currentContent;
			try
			{
				currentContent = MSBuildFile.Parse(currentFileContents, preserveFormatting: true);
			}
			catch (Exception ex)
			{
				throw LogBuildException(logger, ex, String.Format("Error while trying to parse XML file {0}.", fileName));
			}

			ProjectRootElement newContent;
			try
			{
				newContent = MSBuildFile.Parse(newFileContents);
			}
			catch (Exception ex)
			{
				throw LogBuildException(logger, ex, String.Format("Error while trying to parse XML new data for file {0} ('{1}').", fileName, newFileContents));
			}

			// Create dictionaries with key == Condition of each <PropertyGroup> and value == <PropertyGroup> element itself for both current and new document.
			Dictionary<string, ProjectPropertyGroupElement> currentPropertyGroups = GetPropertyGroupsByCondition(currentContent);
			Dictionary<string, ProjectPropertyGroupElement> newPropertyGroups = GetPropertyGroupsByCondition(newContent);

			bool needsSaving = false;

			// Go over every <PropertyGroup> in new document.
			foreach ((string condition, ProjectPropertyGroupElement newPropertyGroup) in newPropertyGroups)
			{
				// Check if new document <PropertyGroup> contains any properties that we need to patch in the current document.
				if (newPropertyGroup.Properties.Any(property => userFileSettings.PropertiesToPatch.Contains(property.Name)) == false)
				{
					continue;
				}

				// Check if <PropertyGroup> with same "Condition" attribute already exist in the current document.
				// If yes, update required properties in existing <PropertyGroup> but preserve any other property in current document order.
				if (currentPropertyGroups.TryGetValue(condition, out ProjectPropertyGroupElement? currentPropertyGroup))
				{
					// Preserve values from current document for relevant properties by patching corresponding properties in new document.
					IEnumerable<ProjectPropertyElement> propertiesToPreserveValuesFrom = currentPropertyGroup.Properties.Where(property => userFileSettings.PropertiesToPatchOrderButPreserveValue.Contains(property.Name));
					foreach (ProjectPropertyElement currentProperty in propertiesToPreserveValuesFrom)
					{
						ProjectPropertyElement? newProperty = newPropertyGroup.Properties.FirstOrDefault(property => property.Name == currentProperty.Name);
						if (newProperty != null && newProperty.Value != currentProperty.Value)
						{
							newProperty.Value = currentProperty.Value;
						}
					}

					ProjectPropertyElement[] currentPropertyGroupElementsForPatch = [.. currentPropertyGroup.Properties.Where(property => userFileSettings.PropertiesToPatch.Contains(property.Name))];
					ProjectPropertyElement[] newPropertyGroupElementsForPatch = [.. newPropertyGroup.Properties.Where(property => userFileSettings.PropertiesToPatch.Contains(property.Name))];

					// Check if all properties are already has the correct value and order, and skip patching if so.
					if (currentPropertyGroupElementsForPatch.Length == newPropertyGroupElementsForPatch.Length &&
						!currentPropertyGroupElementsForPatch.Where((currentProperty, i) => currentProperty.Name != newPropertyGroupElementsForPatch[i].Name || currentProperty.Value != newPropertyGroupElementsForPatch[i].Value).Any())
					{
						continue;
					}

					// Add new properties to the end of existing <PropertyGroup> in the order as they are defined in new document, and remove all existing properties
					// that we need to update, because the order of properties is important for MSBuild when one property uses a value of another property.
					// The new properties are added first, so that each is added after an element and takes the indentation of that element.
					foreach (ProjectPropertyElement newProperty in newPropertyGroupElementsForPatch)
					{
						ProjectPropertyElement copy = currentContent.CreatePropertyElement(newProperty.Name);
						currentPropertyGroup.AppendChild(copy);
						copy.CopyFrom(newProperty);
					}
					foreach (ProjectPropertyElement currentProperty in currentPropertyGroupElementsForPatch)
					{
						currentPropertyGroup.RemoveChild(currentProperty);
					}

					needsSaving = true;
				}
				else // Otherwise add new <PropertyGroup> as-is to the end of existing document.
				{
					ProjectPropertyGroupElement copy = currentContent.CreatePropertyGroupElement();
					currentContent.AppendChild(copy);
					copy.DeepCopyFrom(newPropertyGroup);
					needsSaving = true;
				}
			}

			if (needsSaving)
			{
				try
				{
					// A patched file starts with a UTF-8 byte order mark and has no final line break
					File.WriteAllText(fileName, MSBuildFile.Save(currentContent).TrimEnd(), Encoding.UTF8);
					logger.LogDebug("Patching {Path}.", Path.GetFileName(fileName));
				}
				catch (Exception ex)
				{
					throw LogBuildException(logger, ex, String.Format("Error while trying to write file {0}. The file is probably read-only.", fileName));
				}
			}
			else
			{
				logger.LogDebug("{Path} doesn't require patching.", Path.GetFileName(fileName));
			}

			return true;
		}

		/// <summary>
		/// Reads the text of an XML file in the encoding that its byte order mark or XML declaration names
		/// </summary>
		/// <param name="fileName">Path of the file</param>
		/// <returns>The text of the file</returns>
		/// <exception cref="XmlException">The file does not start with well-formed XML</exception>
		private static string ReadXmlFile(string fileName)
		{
			Encoding encoding;
			using (FileStream stream = File.OpenRead(fileName))
			using (XmlTextReader xmlReader = new(stream) { DtdProcessing = DtdProcessing.Prohibit })
			{
				xmlReader.MoveToContent();
				encoding = xmlReader.Encoding ?? Encoding.UTF8;
			}
			return File.ReadAllText(fileName, encoding);
		}

		/// <summary>
		/// Reads a whole XML text and gets the namespace of its root element
		/// </summary>
		/// <param name="text">The XML text</param>
		/// <returns>The namespace URI of the root element, or an empty string for none</returns>
		/// <exception cref="XmlException">The text is not well-formed XML</exception>
		private static string ReadRootNamespace(string text)
		{
			using StringReader stringReader = new(text);
			using XmlReader xmlReader = XmlReader.Create(stringReader);
			xmlReader.MoveToContent();
			string rootNamespace = xmlReader.NamespaceURI;
			while (xmlReader.Read())
			{
			}
			return rootNamespace;
		}

		/// <summary>
		/// Maps the Condition attribute of each property group of a file, at any depth, to the group
		/// </summary>
		/// <param name="root">The root element of the file</param>
		/// <returns>The property groups that have a Condition attribute, which may be empty, by its value</returns>
		/// <exception cref="ArgumentException">Two property groups have the same Condition</exception>
		private static Dictionary<string, ProjectPropertyGroupElement> GetPropertyGroupsByCondition(ProjectRootElement root)
		{
			return root.AllChildren.OfType<ProjectPropertyGroupElement>().Where(group => group.ConditionLocation != null).ToDictionary(group => group.Condition);
		}

		/// <summary>
		/// Logs an error message and creates the build exception that reports it
		/// </summary>
		/// <param name="logger">Logger for output</param>
		/// <param name="innerException">The exception that caused the error</param>
		/// <param name="message">The error message</param>
		/// <returns>The build exception</returns>
		private static BuildException LogBuildException(ILogger logger, Exception innerException, string message)
		{
			logger.LogError("{Message}", message);
			return new BuildException(innerException, message);
		}

		private class ProjectConfigurationForGenerator : ProjectBuildConfiguration
		{
			public override string ConfigurationName => _combination.ProjectConfigurationName;
			public override string BuildCommand => $"{EscapePath(MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(_commandBuilder.BuildScript)))} {_commandBuilder.GetBuildArguments()}";

			private readonly ProjectConfigAndTargetCombination _combination;
			private readonly BuildCommandBuilder _commandBuilder;

			public ProjectConfigurationForGenerator(ProjectConfigAndTargetCombination inCombination, BuildCommandBuilder inCommandBuilder)
			{
				_combination = inCombination;
				_commandBuilder = inCommandBuilder;
			}
		}

		/// <summary>
		/// Write additional Target elements if needed by per-platform generators.
		/// </summary>
		/// <param name="projectPlatforms"></param>
		/// <param name="platformProjectGenerators"></param>
		/// <param name="vcProjectFile">Receives the Target elements</param>
		private void WriteTargets(List<UnrealTargetPlatform> projectPlatforms, PlatformProjectGeneratorCollection platformProjectGenerators, ProjectRootElement vcProjectFile)
		{
			foreach (UnrealTargetPlatform platform in projectPlatforms)
			{
				PlatformProjectGenerator? projGenerator = platformProjectGenerators.GetPlatformProjectGenerator(platform, true);
				if (projGenerator != null && projGenerator.HasVisualStudioTargets(platform))
				{
					IEnumerable<ProjectConfigAndTargetCombination> platformCombinations = _projectConfigAndTargetCombinations!.Where(combination => combination.Platform == platform);

					if (platformCombinations.Any())
					{
						List<ProjectBuildConfiguration> platformConfigurations = [.. platformCombinations.Select(combination =>
							{
								string uprojectPath = "";
								if (IsForeignProject)
								{
									uprojectPath = String.Format("\"{0}\"", InsertPathVariables(combination.ProjectTarget!.UnrealProjectFilePath!));
								}

								BuildCommandBuilder builder = CreateArgumentsBuilder(combination, uprojectPath, projGenerator);

								return new ProjectConfigurationForGenerator(combination, builder) as ProjectBuildConfiguration;
							}
						)];

						StringBuilder targets = new();
						projGenerator.GetVisualStudioTargetsString(platform, platformConfigurations, targets);
						MSBuildFile.AppendFragment(vcProjectFile, targets.ToString(), $"{nameof(PlatformProjectGenerator.GetVisualStudioTargetsString)} of {platform}");
					}
				}
			}
		}

		/// <summary>
		/// Appends a Filter item to the .vcxproj.filters file for each leading directory of a filter path that has none yet
		/// </summary>
		/// <param name="filterRelativeSourceDirectory">The filter path of a file</param>
		/// <param name="filtersItemGroup">The item group of the .vcxproj.filters file</param>
		/// <param name="filterDirectories">The directories that have a Filter item, which receives the appended ones</param>
		/// <returns>True if a Filter item was appended</returns>
		internal static bool EnsureFilterPathExists(string filterRelativeSourceDirectory, ProjectItemGroupElement filtersItemGroup, HashSet<string> filterDirectories)
		{
			// We only want each directory to appear once in the filters file
			string pathRemaining = Utils.CleanDirectorySeparators(filterRelativeSourceDirectory);
			bool filtersFileIsNeeded = false;
			if (!filterDirectories.Contains(pathRemaining))
			{
				// Make sure all subdirectories leading up to this directory each have their own filter, too!
				List<string> allDirectoriesInPath = [];
				string pathSoFar = "";
				for (; ; )
				{
					if (pathRemaining.Length > 0)
					{
						int slashIndex = pathRemaining.IndexOf(Path.DirectorySeparatorChar, StringComparison.Ordinal);
						string splitDirectory;
						if (slashIndex != -1)
						{
							splitDirectory = pathRemaining.Substring(0, slashIndex);
							pathRemaining = pathRemaining.Substring(splitDirectory.Length + 1);
						}
						else
						{
							splitDirectory = pathRemaining;
							pathRemaining = "";
						}
						if (!String.IsNullOrEmpty(pathSoFar))
						{
							pathSoFar += Path.DirectorySeparatorChar;
						}
						pathSoFar += splitDirectory;

						allDirectoriesInPath.Add(pathSoFar);
					}
					else
					{
						break;
					}
				}

				foreach (string leadingDirectory in allDirectoriesInPath)
				{
					if (filterDirectories.Add(leadingDirectory))
					{
						MSBuildFile.AppendItem(filtersItemGroup, "Filter", MSBuildEscaping.EscapeLiteral(leadingDirectory));

						filtersFileIsNeeded = true;
					}
				}
			}

			return filtersFileIsNeeded;
		}

		private enum VCFileType
		{
			None,
			CCode,
			Header,
			Inline,
			Resource,
			Manifest,
		};

		/// <summary>
		/// Returns the VCFileType string based on the VCFileType enum.
		/// </summary>
		/// <param name="fileType"></param>
		/// <returns>Name of the element in MSBuild project file for this file type</returns>
		private string GetVCFileTypeString(VCFileType fileType)
		{
			switch (fileType)
			{
				default:
				case VCFileType.None:
					return "None";
				case VCFileType.CCode:
					return "ClCompile";
				case VCFileType.Header:
					return _settings.HeadersAsClCompile ? "ClCompile" : "ClInclude";
				case VCFileType.Inline:
					return "ClInclude";
				case VCFileType.Resource:
					return "ResourceCompile";
				case VCFileType.Manifest:
					return "Manifest";
			}
		}

		private static bool CanVCFileTypeBeIncluded(VCFileType fileType)
		{
			return fileType == VCFileType.Header || fileType == VCFileType.Inline;
		}

		private bool CanVCFileTypeBeCompiled(VCFileType fileType)
		{
			return fileType == VCFileType.CCode || (fileType == VCFileType.Header && _settings.HeadersAsClCompile);
		}

		/// <summary>
		/// Returns the VCFileType enum value based on the file path.
		/// </summary>
		/// <param name="path">The path of the file to return type for.</param>
		/// <returns>VCFileType enum value for this file.</returns>
		private static VCFileType GetVCFileType(string path)
		{
			// What type of file is this?
			if (path.EndsWith(".h", StringComparison.InvariantCultureIgnoreCase))
			{
				return VCFileType.Header;
			}
			if (path.EndsWith(".inl", StringComparison.InvariantCultureIgnoreCase))
			{
				return VCFileType.Inline;
			}
			if (path.EndsWith(".cpp", StringComparison.InvariantCultureIgnoreCase))
			{
				return VCFileType.CCode;
			}
			if (path.EndsWith(".rc", StringComparison.InvariantCultureIgnoreCase))
			{
				return VCFileType.Resource;
			}
			if (path.EndsWith(".manifest", StringComparison.InvariantCultureIgnoreCase))
			{
				return VCFileType.Manifest;
			}

			return VCFileType.None;
		}

		private BuildCommandBuilder CreateArgumentsBuilder(ProjectConfigAndTargetCombination combination, string uprojectPath, PlatformProjectGenerator? projGenerator)
		{
			BuildCommandBuilder builder = new(new VSSettings(combination.Platform!.Value, combination.Configuration, _projectFileFormat, combination.Architecture),
				combination.ProjectTarget!, uprojectPath, _buildToolOverride)
			{
				ProjectGenerator = projGenerator,
				EditorDependsOnShaderCompileWorker = _settings.EditorDependsOnShaderCompileWorker,
				BuildLiveCodingConsole = _settings.BuildLiveCodingConsole,
				AddFastPDBToProjects = _settings.AddFastPDBToProjects,
				IsForeignProject = IsForeignProject,
				UsePrecompiled = _usePrecompiled,
				// Always include a flag to format log messages for MSBuild
				IsFromMSBuild = true
			};

			return builder;
		}

		/// <summary>
		/// Appends the property group that overrides the default AdditionalOptions for one project configuration, unless the options match the default
		/// </summary>
		/// <param name="root">The project file</param>
		/// <param name="projectConfigurationAndPlatformName">The 'Configuration|Platform' name of the project configuration</param>
		/// <param name="additionalOptions">AdditionalOptions of the project configuration</param>
		/// <param name="defaultAdditionalOptions">AdditionalOptions written for all configurations</param>
		internal static void AppendAdditionalOptionsOverride(ProjectRootElement root, string? projectConfigurationAndPlatformName, string additionalOptions, string defaultAdditionalOptions)
		{
			if (additionalOptions == defaultAdditionalOptions)
			{
				return;
			}

			// The condition includes the configuration because platforms without Visual Studio support share the VS platform name of the host platform
			MSBuildFile.AppendPropertyGroup(root, "'$(Configuration)|$(Platform)'=='" + projectConfigurationAndPlatformName + "'").AddProperty("AdditionalOptions", additionalOptions);
		}

		/// <summary>
		/// Creates the target rules and the executable facts for the platform, configuration and architecture of a combination
		/// </summary>
		/// <param name="combination">The combination to create facts for</param>
		/// <returns>The facts, or null if the combination writes no build configuration</returns>
		private static CombinationFacts? CreateCombinationFacts(ProjectConfigAndTargetCombination combination)
		{
			ProjectTarget? projectTarget = combination.ProjectTarget;
			if (projectTarget == null || combination.Platform == null)
			{
				return null;
			}

			UnrealTargetPlatform platform = combination.Platform.Value;
			if (Unreal.IsEngineInstalled() && projectTarget.TargetRules != null && !projectTarget.SupportedPlatforms.Contains(platform))
			{
				return null;
			}

			return CombinationFacts.Create(new ProjectTargetMatrixEntry(combination.Configuration, platform, projectTarget), combination.Architecture);
		}

		/// <summary>
		/// Gets the target rules of a combination
		/// </summary>
		/// <param name="combinationFacts">The facts of the combination from CreateCombinationFacts, or null</param>
		/// <returns>The rules created for the combination, the target's default rules if their creation failed, or null without facts</returns>
		private static TargetRules? GetCombinationRules(CombinationFacts? combinationFacts)
		{
			return combinationFacts == null ? null : combinationFacts.Rules ?? combinationFacts.Entry.Target.TargetRules;
		}

		/// <summary>
		/// Parses a .vcxproj.filters or .vcxproj.user file that has the header of a project file format and no elements
		/// </summary>
		/// <param name="projectFileFormat">The Visual Studio project file format</param>
		/// <returns>The root element of the file</returns>
		private static ProjectRootElement ParseEmptyProjectFile(VCProjectFileFormat projectFileFormat)
		{
			return MSBuildFile.Parse(String.Join(Environment.NewLine,
				"<?xml version=\"1.0\" encoding=\"utf-8\"?>",
				$"<Project ToolsVersion=\"{VCProjectFileGenerator.GetProjectFileToolVersionString(projectFileFormat)}\" xmlns=\"{MSBuildFile.Namespace}\">",
				"</Project>"));
		}

		/// <summary>
		/// Writes the property groups of one project configuration
		/// </summary>
		/// <param name="projectName">Name of the project</param>
		/// <param name="combination">Configuration to write</param>
		/// <param name="combinationFacts">Target rules and executable of the configuration created by CreateCombinationFacts, or null</param>
		/// <param name="derivedCommandLineKind">Kind of rebuild and clean command lines that a shared property sheet derives, so they are not written</param>
		/// <param name="vcProjectFile">Receives the project file elements</param>
		/// <param name="platformProjectGenerators">Platform project generators</param>
		/// <param name="userFileRoot">Receives the user file elements, or null</param>
		/// <param name="vcUserFileSettings">User file settings, or null</param>
		/// <returns>Kind of the rebuild and clean command lines of the configuration</returns>
		private NMakeCommandLineKind WriteConfiguration(string projectName, ProjectConfigAndTargetCombination combination, CombinationFacts? combinationFacts, NMakeCommandLineKind derivedCommandLineKind, ProjectRootElement vcProjectFile, PlatformProjectGeneratorCollection platformProjectGenerators, ProjectRootElement? userFileRoot, VisualStudioUserFileSettings? vcUserFileSettings)
		{
			NMakeCommandLineKind commandLineKind = NMakeCommandLineKind.Literal;
			UnrealTargetConfiguration configuration = combination.Configuration;

			PlatformProjectGenerator? projGenerator = combination.Platform != null ? platformProjectGenerators.GetPlatformProjectGenerator(combination.Platform.Value, true) : null;

			FileReference? uprojectPathNullable = combination.ProjectTarget?.UnrealProjectFilePath;
			string uprojectPath = "";
			if (uprojectPathNullable != null)
			{
				uprojectPath = String.Format("\"{0}\"", InsertPathVariables(uprojectPathNullable));
			}

			string condition = "'$(Configuration)|$(Platform)'=='" + combination.ProjectConfigurationAndPlatformName + "'";
			string conditionString = "Condition=\"" + condition + "\"";

			{
				// Add custom import info
				if (projGenerator != null)
				{
					StringBuilder customImportGroupInfo = new();
					projGenerator.GetVisualStudioImportGroupProperties(new(combination.Platform!.Value, configuration, _projectFileFormat, null), customImportGroupInfo);
					if (customImportGroupInfo.Length != 0)
					{
						ProjectImportGroupElement propertySheets = MSBuildFile.AppendImportGroup(vcProjectFile, "PropertySheets", condition);
						MSBuildFile.AppendFragment(propertySheets, customImportGroupInfo.ToString(), $"{nameof(PlatformProjectGenerator.GetVisualStudioImportGroupProperties)} of {combination.Platform}");
					}
				}

				DirectoryReference projectDirectory = ProjectFilePath.Directory;
				FileReference? nmakePath = null;

				if (IsStubProject)
				{
					ProjectPropertyGroupElement stubProperties = MSBuildFile.AppendPropertyGroup(vcProjectFile, condition);
					stubProperties.AddProperty("NMakeBuildCommandLine", "@rem Nothing to do.");
					stubProperties.AddProperty("NMakeReBuildCommandLine", "@rem Nothing to do.");
					stubProperties.AddProperty("NMakeCleanCommandLine", "@rem Nothing to do.");
					if (ProjectFileGenerator.VisualStudioLinux)
					{
						stubProperties.AddProperty("BuildCommandLine", "$(NMakeBuildCommandLine)");
						stubProperties.AddProperty("ReBuildCommandLine", "$(NMakeReBuildCommandLine)");
						stubProperties.AddProperty("CleanCommandLine", "$(NMakeCleanCommandLine)");
						stubProperties.AddProperty("LocalBuildOutputs", String.Empty);
						stubProperties.AddProperty("SourcesToCopyRemotelyOverride", String.Empty);
					}
				}
				else if (Unreal.IsEngineInstalled() && combination.ProjectTarget != null && combination.ProjectTarget.TargetRules != null &&
					(combination.Platform == null || !combination.ProjectTarget.SupportedPlatforms.Contains(combination.Platform.Value)))
				{
					string targetName = combination.ProjectTarget.TargetFilePath.GetFileNameWithoutAnyExtensions();
					string validPlatforms = String.Join(", ", combination.ProjectTarget.SupportedPlatforms.Select(x => x.ToString()));
					string unsupportedCommandLine = $"@echo {combination.Platform} is not a supported platform for {targetName}. Valid platforms are {validPlatforms}.";

					ProjectPropertyGroupElement unsupportedProperties = MSBuildFile.AppendPropertyGroup(vcProjectFile, condition);
					unsupportedProperties.AddProperty("NMakeBuildCommandLine", unsupportedCommandLine);
					unsupportedProperties.AddProperty("NMakeReBuildCommandLine", unsupportedCommandLine);
					unsupportedProperties.AddProperty("NMakeCleanCommandLine", unsupportedCommandLine);
					unsupportedProperties.AddProperty("NMakeOutput", String.Empty);
					if (ProjectFileGenerator.VisualStudioLinux)
					{
						unsupportedProperties.AddProperty("BuildCommandLine", "$(NMakeBuildCommandLine)");
						unsupportedProperties.AddProperty("ReBuildCommandLine", "$(NMakeReBuildCommandLine)");
						unsupportedProperties.AddProperty("CleanCommandLine", "$(NMakeCleanCommandLine)");
						unsupportedProperties.AddProperty("LocalBuildOutputs", String.Empty);
						unsupportedProperties.AddProperty("SourcesToCopyRemotelyOverride", String.Empty);
					}
				}
				else
				{
					UnrealTargetPlatform platform = combination.Platform!.Value;
					TargetRules? combinationRules = GetCombinationRules(combinationFacts);
					if (combinationFacts == null || combinationRules == null || combination.ProjectTarget == null)
					{
						throw new BuildException($"Could not create target rules for {combination}.");
					}
					TargetRules targetRulesObject = combinationRules;
					FileReference targetFilePath = combination.ProjectTarget.TargetFilePath;
					VSSettings vsSettings = new(platform, configuration, _projectFileFormat, null);
					if (combination.Architecture != null)
					{
						vsSettings.Architecture = combination.Architecture;
					}

					// Setup output path
					CombinationExecutable executable = combinationFacts.GetExecutable(ExecutablePathPolicy.VCProject);
					DirectoryReference rootOutputDirectory = executable.RootDirectory;
					nmakePath = executable.File ?? throw new BuildException($"Could not create the NMake output path for {combination}.");

					ProjectPropertyGroupElement configurationProperties = MSBuildFile.AppendPropertyGroup(vcProjectFile, condition);

					if (projGenerator != null)
					{
						StringBuilder pathsStringBuilder = new();
						projGenerator.GetVisualStudioPathsEntries(vsSettings, targetRulesObject.Type, targetFilePath, ProjectFilePath, nmakePath, pathsStringBuilder);
						MSBuildFile.AppendFragment(configurationProperties, pathsStringBuilder.ToString(), $"{nameof(PlatformProjectGenerator.GetVisualStudioPathsEntries)} of {platform}");
					}

					// This is the standard UE based project NMake build line:
					//	..\..\Build\BatchFiles\Build.bat <TARGETNAME> <PLATFORM> <CONFIGURATION>
					//	ie ..\..\Build\BatchFiles\Build.bat BlankProgram Win64 Debug

					BuildCommandBuilder builder = CreateArgumentsBuilder(combination, uprojectPath, projGenerator);
					string buildArguments = builder.GetBuildArguments();

					// NMake Build command line
					if (targetRulesObject.IsTestTarget)
					{
						commandLineKind = NMakeCommandLineKind.Test;
						configurationProperties.AddProperty("NMakeBuildCommandLine", $"$(BuildBatchScript) {buildArguments} -Mode=Test");
						if (derivedCommandLineKind != commandLineKind)
						{
							configurationProperties.AddProperty("NMakeReBuildCommandLine", $"$(BuildBatchScript) {buildArguments} -Mode=Test -RebuildTests");
							configurationProperties.AddProperty("NMakeCleanCommandLine", $"$(BuildBatchScript) {buildArguments} -Mode=Test -CleanTests");
						}
					}
					else
					{
						commandLineKind = NMakeCommandLineKind.Standard;
						configurationProperties.AddProperty("NMakeBuildCommandLine", $"$(BuildBatchScript) {buildArguments}");
						if (derivedCommandLineKind != commandLineKind)
						{
							configurationProperties.AddProperty("NMakeReBuildCommandLine", $"$(RebuildBatchScript) {buildArguments}");
							configurationProperties.AddProperty("NMakeCleanCommandLine", $"$(CleanBatchScript) {buildArguments}");
						}
					}
					if (targetRulesObject.bBuildConsoleAppOnly)
					{
						configurationProperties.AddProperty("NMakeOutput", MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(UEBuildBinary.GetAdditionalConsoleAppPath(new FileReference(nmakePath.FullName)))));
					}
					else
					{
						configurationProperties.AddProperty("NMakeOutput", MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(nmakePath)));
					}
					if (ProjectFileGenerator.VisualStudioLinux)
					{
						configurationProperties.AddProperty("BuildCommandLine", "$(NMakeBuildCommandLine)");
						configurationProperties.AddProperty("ReBuildCommandLine", "$(NMakeReBuildCommandLine)");
						configurationProperties.AddProperty("CleanCommandLine", "$(NMakeCleanCommandLine)");
						if (targetRulesObject.Platform.IsInGroup(UnrealPlatformGroup.Linux))
						{
							configurationProperties.AddProperty("LocalBuildOutputs", $"{MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(nmakePath))};{MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(nmakePath.ChangeExtension(".debug")))};{MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(nmakePath.ChangeExtension(".sym")))}");
							configurationProperties.AddProperty("PreLaunchCommand", $"chmod +x $(RemoteDeployDir)/{MSBuildEscaping.EscapeLiteral(nmakePath.GetFileName())}");
							configurationProperties.AddProperty("RemoteDebuggerCommand", $"$(RemoteDeployDir)/{MSBuildEscaping.EscapeLiteral(nmakePath.GetFileName())}");
						}
					}

					if (targetRulesObject.Type == TargetType.Game || targetRulesObject.Type == TargetType.Client || targetRulesObject.Type == TargetType.Server)
					{
						// Allow platforms to add any special properties they require
						StringBuilder gameProperties = new();
						platformProjectGenerators.GenerateGamePlatformSpecificProperties(platform, configuration, targetRulesObject.Type, gameProperties, rootOutputDirectory, targetFilePath);
						MSBuildFile.AppendFragment(configurationProperties, gameProperties.ToString(), $"{nameof(PlatformProjectGenerator.GenerateGameProperties)} of {platform}");
					}
					else if (targetRulesObject.Type == TargetType.Editor && targetRulesObject.ProjectFile != null && targetRulesObject.LinkType == TargetLinkType.Modular && targetRulesObject.BuildEnvironment == TargetBuildEnvironment.Unique)
					{
						configurationProperties.AddProperty("LocalDebuggerCommandArguments", $"{targetRulesObject.Name} -Project=\"{MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(targetRulesObject.ProjectFile))}\"");
					}

					if (projGenerator != null)
					{
						MSBuildFile.AppendFragment(vcProjectFile, projGenerator.GetVisualStudioLayoutDirSection(vsSettings, conditionString, combination.ProjectTarget.TargetRules!.Type, combination.ProjectTarget.TargetFilePath, ProjectFilePath, nmakePath), $"{nameof(PlatformProjectGenerator.GetVisualStudioLayoutDirSection)} of {platform}");
					}

					string buildArgumentsForFileCompiles = builder.GetBuildArguments(allowExtraTargets: false);
					ProjectItemDefinitionGroupElement itemDefinitions = MSBuildFile.AppendItemDefinitionGroup(vcProjectFile, condition);
					itemDefinitions.AddItemDefinition("NMakeCompile").AddMetadata("NMakeCompileFileCommandLine", $"$(BuildBatchScript) {buildArgumentsForFileCompiles} -WorkingDir=$(MSBuildProjectDirectory) -Files=$(SelectedFiles)");
					if (targetRulesObject.bIsBuildingConsoleApplication)
					{
						// Let Visual Studio keep the console window open when debugging stops. Ignored by the build.
						itemDefinitions.AddItemDefinition("Link").AddMetadata("SubSystem", "Console");
					}
					if (ProjectFileGenerator.VisualStudioLinux && targetRulesObject.Platform.IsInGroup(UnrealPlatformGroup.Linux))
					{
						itemDefinitions.AddItemDefinition("PostBuildEvent").AddMetadata("AdditionalSourcesToCopyMapping", String.Format("{0}:=$(RemoteDeployDir)/{1};{2}:=$(RemoteDeployDir)/{3};{4}:=$(RemoteDeployDir)/{5}",
							MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(nmakePath)), MSBuildEscaping.EscapeLiteral(nmakePath.GetFileName()),
							MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(nmakePath.ChangeExtension(".debug"))), MSBuildEscaping.EscapeLiteral(nmakePath.ChangeExtension(".debug").GetFileName()),
							MSBuildEscaping.EscapeLiteral(NormalizeProjectPath(nmakePath.ChangeExtension(".sym"))), MSBuildEscaping.EscapeLiteral(nmakePath.ChangeExtension(".sym").GetFileName())));
					}
				}

				if (userFileRoot != null && vcUserFileSettings != null && combination.ProjectTarget != null)
				{
					TargetRules targetRulesObject = combination.ProjectTarget.TargetRules!;

					if (projGenerator != null)
					{
						string? foreignUProjectPath = (IsForeignProject && !String.IsNullOrEmpty(uprojectPath)) ? uprojectPath : null;
						MSBuildFile.AppendFragment(userFileRoot, projGenerator.GetVisualStudioUserFileStrings(vcUserFileSettings, new(combination.Platform!.Value, configuration, _projectFileFormat, combination.Architecture), conditionString, targetRulesObject, combination.ProjectTarget.TargetFilePath, ProjectFilePath, nmakePath, projectName, uprojectPath, foreignUProjectPath), $"{nameof(PlatformProjectGenerator.GetVisualStudioUserFileStrings)} of {combination.Platform}");
					}
				}
			}

			return commandLineKind;
		}
	}

	/// <summary>
	/// IntelliSense data that the IntelliSense properties of the configurations of a project file are written from
	/// </summary>
	/// <param name="BaseDirToBuildEnvironment">The build environment of each module directory</param>
	/// <param name="ModuleDirToForceIncludePaths">The forced include text of each module directory</param>
	/// <param name="ModuleDirToPchHeaderFile">The precompiled header of each module directory, where null stops the lookup in parent directories</param>
	/// <param name="PreprocessorDefinitions">The preprocessor definitions</param>
	/// <param name="IntermediateDirectoryToken">The value of the intermediate directory token, or null</param>
	/// <param name="GeneratedCodeDirectoryToken">The value of the generated code directory token, or null</param>
	/// <param name="ProjectConfigurationAndPlatformNames">The 'Configuration|Platform' names of the project configurations that use the data set</param>
	internal sealed record VCIntelliSenseData(Dictionary<DirectoryReference, ProjectFile.BuildEnvironment> BaseDirToBuildEnvironment, Dictionary<DirectoryReference, string> ModuleDirToForceIncludePaths, Dictionary<DirectoryReference, string?> ModuleDirToPchHeaderFile, List<string> PreprocessorDefinitions, string? IntermediateDirectoryToken, string? GeneratedCodeDirectoryToken, List<string> ProjectConfigurationAndPlatformNames);
}
