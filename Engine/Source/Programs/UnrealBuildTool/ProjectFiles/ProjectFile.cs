// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;
using Microsoft.Extensions.Logging;

namespace UnrealBuildTool
{
	abstract class ProjectFile
	{
		/// <summary>
		/// Represents a single source file (or other type of file) in a project
		/// </summary>
		public class SourceFile
		{
			/// <summary>
			/// Constructor
			/// </summary>
			/// <param name="inReference">Path to the source file on disk</param>
			/// <param name="inBaseFolder">The directory on this the path within the project will be relative to</param>
			public SourceFile(FileReference inReference, DirectoryReference? inBaseFolder)
			{
				Reference = inReference;
				BaseFolder = inBaseFolder;
			}

			/// <summary>
			/// File path to file on disk
			/// </summary>
			public FileReference Reference
			{
				get;
				private set;
			}

			/// <summary>
			/// Optional directory that overrides where files in this project are relative to when displayed in the IDE.  If null, will default to the project's BaseFolder.
			/// </summary>
			public DirectoryReference? BaseFolder
			{
				get;
				private set;
			}

			/// <summary>
			/// Define ToString() so the debugger can show the name in watch windows
			/// </summary>
			public override string ToString()
			{
				return Reference.ToString();
			}
		}

		/// <summary>
		/// Constructs a new project file object
		/// </summary>
		/// <param name="projectFilePath">The path to the project file, relative to the primary project file</param>
		/// <param name="baseDir">The base directory for files within this project</param>
		protected ProjectFile(FileReference projectFilePath, DirectoryReference baseDir)
		{
			ProjectFilePath = projectFilePath;
			BaseDir = baseDir;

			ShouldBuildByDefaultForSolutionTargets = true;
			IntelliSenseCppVersion = CppStandardVersion.Default;
		}

		/// Project file path
		public FileReference ProjectFilePath
		{
			get;
			protected set;
		}

		/// <summary>
		/// The base directory for files within this project
		/// </summary>
		public DirectoryReference BaseDir
		{
			get;
			set;
		}

		/// Returns true if this is a generated project (as opposed to an imported project)
		public bool IsGeneratedProject
		{
			get;
			set;
		}

		/// Returns true if this is a "stub" project.  Stub projects function as simple containers for source files
		/// and are never actually "built" by the primary project.  Stub projects are always "generated" projects.
		public bool IsStubProject
		{
			get;
			set;
		}

		/// Returns true if this is a foreign project, and requires UBT to be passed the path to the .uproject file 
		/// on the command line.
		public bool IsForeignProject
		{
			get;
			set;
		}

		/// Returns true if this is a content only project, and will be re-using the engine targets
		public bool IsContentOnlyProject
		{
			get;
			set;
		}

		/// Returns true if this is a project without source code, but some build setting requires it to be compiled as code, which will make
		/// a unique executable, instead of using UnrealGame, etc
		/// @note: Currently unused by any generator, but a future generator may make use of it
		public bool IsHybridContentOnlyProject
		{
			get;
			set;
		}

		/// Whether this project should be built for all solution targets
		public bool ShouldBuildForAllSolutionTargets
		{
			get;
			set;
		}

		/// Whether this project should be built by default. Can still be built from the IDE through the context menu.
		public bool ShouldBuildByDefaultForSolutionTargets
		{
			get;
			set;
		}

		/// <summary>
		/// C++ version which is used in this project.
		/// </summary>
		public CppStandardVersion IntelliSenseCppVersion
		{
			get;
			protected set;
		}

		/// <summary>
		/// Information for IntelliSense: whether coroutines are enabled
		/// </summary>
		public bool IntelliSenseEnableCoroutines
		{
			get;
			protected set;
		}

		/// All of the targets in this project.  All non-stub projects must have at least one target.
		public readonly List<Project> ProjectTargets = [];

		/// <summary>
		/// Checks if a file is already contained
		/// </summary>
		/// <param name="file">Files to check</param>
		public bool Contains(FileReference file)
		{
			return _sourceFileMap.ContainsKey(file);
		}

		/// <summary>
		/// Adds a list of files to this project, ignoring dupes
		/// </summary>
		/// <param name="filesToAdd">Files to add</param>
		/// <param name="baseFolder">The directory the path within the project will be relative to</param>
		public void AddFilesToProject(List<FileReference> filesToAdd, DirectoryReference baseFolder)
		{
			foreach (FileReference curFile in filesToAdd)
			{
				AddFileToProject(curFile, baseFolder);
			}
		}

		/// <summary>
		/// Set of all files that have been added
		/// </summary>
		readonly Dictionary<FileReference, AliasedFile> _aliasedFilesLookup = [];

		public Dictionary<FileReference, AliasedFile>.ValueCollection AliasedFiles => _aliasedFilesLookup.Values;

		/// <summary>
		/// Adds aliased file to the project.
		/// </summary>
		/// <param name="file">Aliased file.</param>
		public void AddAliasedFileToProject(AliasedFile file)
		{
			_aliasedFilesLookup.TryAdd(file.Location, file);
		}

		/// <summary>
		/// Adds a file to this project, ignoring dupes
		/// </summary>
		/// <param name="filePath">Path to the file on disk</param>
		/// <param name="baseFolder">The directory the path within the project will be relative to</param>
		public void AddFileToProject(FileReference filePath, DirectoryReference baseFolder)
		{
			// Check if hasn't already been added as an aliased file
			if (_aliasedFilesLookup.ContainsKey(filePath))
			{
				return;
			}

			// Don't add duplicates
			if (_sourceFileMap.TryGetValue(filePath, out SourceFile? existingFile))
			{
				if (existingFile.BaseFolder != baseFolder)
				{
					throw new BuildException("Trying to add file '" + filePath + "' to project '" + ProjectFilePath + "' when the file already exists, but with a different relative base folder '" + baseFolder + "' is different than the current file's '" + existingFile.BaseFolder + "'!");
				}
			}
			else
			{
				SourceFile? file = AllocSourceFile(filePath, baseFolder);
				if (file != null)
				{
					_sourceFileMap[filePath] = file;
					SourceFiles.Add(file);
				}
			}
		}

		/// <summary>
		/// Splits the definition text into macro name and value (if any).
		/// </summary>
		/// <param name="definition">Definition text</param>
		/// <param name="key">Out: The definition name</param>
		/// <param name="value">Out: The definition value or null if it has none</param>
		/// <returns>Pair representing macro name and value.</returns>
		private static void SplitDefinitionAndValue(string definition, out string key, out string value)
		{
			int equalsIndex = definition.IndexOf('=', StringComparison.Ordinal);
			if (equalsIndex >= 0)
			{
				key = definition.Substring(0, equalsIndex);
				value = definition.Substring(equalsIndex + 1);
			}
			else
			{
				key = definition;
				value = "";
			}
		}

		/// <summary>
		/// Adds information about a module to this project file
		/// </summary>
		/// <param name="module">The module to add</param>
		/// <param name="compileEnvironment">Compile environment for this module</param>
		public virtual void AddModuleForIntelliSense(UEBuildModuleCPP module, CppCompileEnvironment compileEnvironment)
		{
			AddIntelliSensePreprocessorDefinitions(compileEnvironment.Definitions);
			AddIntelliSenseIncludePaths(_systemIncludePaths, compileEnvironment.SystemIncludePaths);
			AddIntelliSenseIncludePaths(_userIncludePaths, compileEnvironment.UserIncludePaths);
			AddModuleBuildEnvironments(BaseDirToBuildEnvironment, module.ModuleDirectories.Select(x => x.Location), compileEnvironment.UserIncludePaths, compileEnvironment.SystemIncludePaths);

			SetIntelliSenseEnableCoroutines(compileEnvironment.EnableCoroutines);
			SetIntelliSenseCppVersion(module.Rules.CppStandard ?? compileEnvironment.CppStandard);
		}

		/// <summary>
		/// Adds the include paths of a module to the build environment of each of its directories, creating the missing build environments
		/// </summary>
		/// <param name="baseDirToBuildEnvironment">The build environments by module directory</param>
		/// <param name="moduleDirectories">The directories of the module</param>
		/// <param name="userIncludePaths">The user include paths of the module</param>
		/// <param name="systemIncludePaths">The system include paths of the module</param>
		internal static void AddModuleBuildEnvironments(Dictionary<DirectoryReference, BuildEnvironment> baseDirToBuildEnvironment, IEnumerable<DirectoryReference> moduleDirectories, IEnumerable<DirectoryReference> userIncludePaths, IEnumerable<DirectoryReference> systemIncludePaths)
		{
			foreach (DirectoryReference baseDir in moduleDirectories)
			{
				BuildEnvironment? buildEnvironment;
				if (!baseDirToBuildEnvironment.TryGetValue(baseDir, out buildEnvironment))
				{
					buildEnvironment = new BuildEnvironment();
					baseDirToBuildEnvironment.Add(baseDir, buildEnvironment);
				}

				AddIntelliSenseIncludePaths(buildEnvironment.SystemIncludePaths, systemIncludePaths);
				AddIntelliSenseIncludePaths(buildEnvironment.UserIncludePaths, userIncludePaths);
			}
		}

		/// <summary>
		/// Adds the preprocessor definitions and undefinitions that the toolchain adds to the compiler arguments of a module to this project file
		/// </summary>
		/// <param name="module">A module that AddModuleForIntelliSense added before</param>
		/// <param name="toolchainDefines">The toolchain defines of the module</param>
		public virtual void AddToolchainDefinesForIntelliSense(UEBuildModuleCPP module, ToolchainDefines toolchainDefines)
		{
			AddIntelliSensePreprocessorDefinitions([.. toolchainDefines.Definitions]);
			foreach (string undefinition in toolchainDefines.Undefinitions)
			{
				if (_knownIntelliSensePreprocessorUndefinitions.Add(undefinition))
				{
					IntelliSensePreprocessorUndefinitions.Add(undefinition);
				}
			}
		}

		/// <summary>
		/// Adds all of the specified preprocessor definitions to this VCProject's list of preprocessor definitions for all modules in the project
		/// </summary>
		/// <param name="newPreprocessorDefinitions">List of preprocessor definitons to add</param>
		public void AddIntelliSensePreprocessorDefinitions(List<string> newPreprocessorDefinitions)
		{
			MergeIntelliSensePreprocessorDefinitions(IntelliSensePreprocessorDefinitions, _knownIntelliSensePreprocessorDefinitions, newPreprocessorDefinitions);
		}

		/// <summary>
		/// Adds preprocessor definitions to a list of definitions, keeping the first value of each name
		/// </summary>
		/// <param name="definitions">The definitions to add to</param>
		/// <param name="knownDefinitions">The definitions added before, ignoring case</param>
		/// <param name="newPreprocessorDefinitions">The definitions to add</param>
		internal static void MergeIntelliSensePreprocessorDefinitions(List<string> definitions, HashSet<string> knownDefinitions, IEnumerable<string> newPreprocessorDefinitions)
		{
			foreach (string newPreprocessorDefinition in newPreprocessorDefinitions)
			{
				// Don't add definitions and value combinations that have already been added for this project
				string curDef = newPreprocessorDefinition;
				if (knownDefinitions.Add(curDef))
				{
					// Go ahead and check to see if the definition already exists, but the value is different
					bool alreadyExists = false;

					SplitDefinitionAndValue(curDef, out string def, out _);

					// Ignore any API macros being import/export; we'll assume they're valid across the whole project
					if (def.EndsWith("_API", StringComparison.Ordinal))
					{
						curDef = def + "=";
					}

					for (int defineIndex = 0; defineIndex < definitions.Count; ++defineIndex)
					{
						SplitDefinitionAndValue(definitions[defineIndex], out string existingDef, out _);
						if (existingDef == def)
						{
							// Already exists, but the value is changing.  We don't bother clobbering values for existing defines for this project.
							alreadyExists = true;
							break;
						}
					}

					if (!alreadyExists)
					{
						definitions.Add(curDef);
					}
				}
			}
		}

		/// <summary>
		/// Adds all of the specified include paths to this VCProject's list of include paths for all modules in the project
		/// </summary>
		/// <param name="collection">The collection to add to</param>
		/// <param name="newIncludePaths">List of include paths to add</param>
		public static void AddIntelliSenseIncludePaths(IncludePathsCollection collection, IEnumerable<DirectoryReference> newIncludePaths)
		{
			foreach (DirectoryReference curPath in newIncludePaths)
			{
				if (collection.AbsolutePaths.Add(curPath))
				{
					// Incoming include paths are relative to the solution directory, but we need these paths to be
					// relative to the project file's directory
					string pathRelativeToProjectFile = NormalizeProjectPath(curPath);
					collection.RelativePaths.Add(pathRelativeToProjectFile);
				}
			}
		}

		/// <summary>
		/// Sets highest C++ version which is used in this project
		/// </summary>
		/// <param name="cppVersion">Version</param>
		public void SetIntelliSenseCppVersion(CppStandardVersion cppVersion)
		{
			if (cppVersion != CppStandardVersion.Default)
			{
				if (cppVersion > IntelliSenseCppVersion)
				{
					IntelliSenseCppVersion = cppVersion;
				}
			}
		}

		/// <summary>
		/// Sets whether coroutines should be enabled or not
		/// </summary>
		/// <param name="value">Should enable them or not</param>
		public void SetIntelliSenseEnableCoroutines(bool value)
		{
			IntelliSenseEnableCoroutines |= value;
		}

		/// <summary>
		/// Writes a project file to disk
		/// </summary>
		/// <param name="inPlatforms">The platforms to write the project files for</param>
		/// <param name="inConfigurations">The configurations to add to the project files</param>
		/// <param name="platformProjectGenerators">The registered platform project generators</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>True on success</returns>
		public virtual bool WriteProjectFile(List<UnrealTargetPlatform> inPlatforms, List<UnrealTargetConfiguration> inConfigurations, PlatformProjectGeneratorCollection platformProjectGenerators, ILogger logger)
		{
			throw new BuildException("UnrealBuildTool cannot automatically generate this project type because WriteProjectFile() was not overridden.");
		}

		/// <summary>
		/// If found writes a debug project file to disk
		/// </summary>
		/// <param name="inPlatforms">The platforms to write the project files for</param>
		/// <param name="inConfigurations">The configurations to add to the project files</param>
		/// <param name="platformProjectGenerators">The registered platform project generators</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>List of project files written</returns>
		public virtual List<Tuple<ProjectFile, string>>? WriteDebugProjectFiles(List<UnrealTargetPlatform> inPlatforms, List<UnrealTargetConfiguration> inConfigurations, PlatformProjectGeneratorCollection platformProjectGenerators, ILogger logger)
		{
			return null;
		}

		public virtual void LoadGUIDFromExistingProject()
		{
		}

		/// <summary>
		/// Allocates a generator-specific source file object
		/// </summary>
		/// <param name="initFilePath">Path to the source file on disk</param>
		/// <param name="initProjectSubFolder">Optional sub-folder to put the file in.  If empty, this will be determined automatically from the file's path relative to the project file</param>
		/// <returns>The newly allocated source file object</returns>
		public virtual SourceFile? AllocSourceFile(FileReference initFilePath, DirectoryReference? initProjectSubFolder = null)
		{
			return new SourceFile(initFilePath, initProjectSubFolder);
		}

		/// <summary>
		/// Takes the given path and tries to rebase it relative to the project or solution directory variables.
		/// </summary>
		public static string NormalizeProjectPath(string inputPath)
		{
			// If the path is rooted in an environment variable, leave it be.
			if (inputPath.StartsWith("$(", StringComparison.Ordinal))
			{
				return inputPath;
			}
			else if (inputPath.EndsWith('\\') || inputPath.EndsWith('/'))
			{
				return NormalizeProjectPath(new DirectoryReference(inputPath));
			}
			else
			{
				return NormalizeProjectPath(new FileReference(inputPath));
			}
		}

		/// <summary>
		/// Takes the given path and tries to rebase it relative to the project.
		/// </summary>
		public static string NormalizeProjectPath(FileSystemReference inputPath)
		{
			// Try to make it relative to the solution directory.
			if (inputPath.IsUnderDirectory(ProjectFileGenerator.PrimaryProjectPath))
			{
				return inputPath.MakeRelativeTo(ProjectFileGenerator.IntermediateProjectFilesPath);
			}
			else
			{
				return inputPath.FullName;
			}
		}

		/// <summary>
		/// Takes the given path and tries to rebase it relative to the project.
		/// </summary>
		public static void NormalizeProjectPath(ref StackStringBuilder outBuilder, FileSystemReference inputPath)
		{
			// Try to make it relative to the solution directory.
			if (inputPath.IsUnderDirectory(ProjectFileGenerator.PrimaryProjectPath))
			{
				inputPath.MakeRelativeTo(ref outBuilder, ProjectFileGenerator.IntermediateProjectFilesPath);
			}
			else
			{
				outBuilder.Append(inputPath.FullName);
			}
		}

		/// <summary>
		/// Takes the given path, normalizes it, and quotes it if necessary.
		/// </summary>
		public static string EscapePath(string inputPath)
		{
			string result = inputPath;
			if (result.Contains(' ', StringComparison.Ordinal))
			{
				result = "\"" + result + "\"";
			}
			return result;
		}

		/// <summary>
		/// Visualizer for the debugger
		/// </summary>
		public override string ToString()
		{
			return ProjectFilePath.ToString();
		}

		/// <summary>
		/// Map of file paths to files in the project.
		/// </summary>
		private readonly Dictionary<FileReference, SourceFile> _sourceFileMap = [];

		/// <summary>
		/// Files in this project
		/// </summary>
		public readonly List<SourceFile> SourceFiles = [];

		/// <summary>
		/// Collection of include paths
		/// </summary>
		public class IncludePathsCollection
		{
			public List<string> RelativePaths = [];
			public HashSet<DirectoryReference> AbsolutePaths = [];
		}

		/// <summary>
		/// Build environment for a particular module
		/// </summary>
		public class BuildEnvironment
		{
			public IncludePathsCollection UserIncludePaths = new();
			public IncludePathsCollection SystemIncludePaths = new();
		}

		/// <summary>
		/// Merged list of include paths for the project
		/// </summary>
		readonly IncludePathsCollection _userIncludePaths = new();

		/// <summary>
		/// Merged list of include paths for the project
		/// </summary>
		readonly IncludePathsCollection _systemIncludePaths = new();

		/// <summary>
		/// Map of base directory to user include paths
		/// </summary>
		protected Dictionary<DirectoryReference, BuildEnvironment> BaseDirToBuildEnvironment = [];

		/// <summary>
		/// Legacy accessor for user search paths
		/// </summary>
		public List<string> IntelliSenseIncludeSearchPaths => _userIncludePaths.RelativePaths;

		/// <summary>
		/// Legacy accessor for system include paths
		/// </summary>
		public List<string> IntelliSenseSystemIncludeSearchPaths => _systemIncludePaths.RelativePaths;

		/// <summary>
		/// List of preprocessor definitions for the project
		/// </summary>
		public readonly List<string> IntelliSensePreprocessorDefinitions = [];

		/// <summary>
		/// List of preprocessor undefinitions for the project, as names
		/// </summary>
		public readonly List<string> IntelliSensePreprocessorUndefinitions = [];

		/// <summary>
		/// Set of unique preprocessor definitions
		/// </summary>
		private readonly HashSet<string> _knownIntelliSensePreprocessorDefinitions = new(StringComparer.InvariantCultureIgnoreCase);

		/// <summary>
		/// Set of unique preprocessor undefinitions
		/// </summary>
		private readonly HashSet<string> _knownIntelliSensePreprocessorUndefinitions = new(StringComparer.Ordinal);
	}
}
