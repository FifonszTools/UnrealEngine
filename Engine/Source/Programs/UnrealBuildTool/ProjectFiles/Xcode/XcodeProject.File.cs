// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Text;
using EpicGames.Core;
using UnrealBuildBase;

namespace UnrealBuildTool.XcodeProjectXcconfig
{
	/// <summary>
	/// Info needed to make a file a member of specific group
	/// </summary>
	class XcodeSourceFile : ProjectFile.SourceFile
	{
		/// <summary>
		/// Constructor
		/// </summary>
		public XcodeSourceFile(FileReference initFilePath, DirectoryReference? initRelativeBaseFolder, string? fileRefGuid = null)
			: base(initFilePath, initRelativeBaseFolder)
		{
			FileGuid = XcodeProjectFileGenerator.MakeXcodeGuid();
			FileRefGuid = fileRefGuid ?? XcodeProjectFileGenerator.MakeXcodeGuid();
		}

		/// <summary>
		/// File Guid for use in Xcode project
		/// </summary>
		public string FileGuid
		{
			get;
			private set;
		}

		public void ReplaceGuids(string newFileGuid, string newFileRefGuid)
		{
			FileGuid = newFileGuid;
			FileRefGuid = newFileRefGuid;
		}

		/// <summary>
		/// File reference Guid for use in Xcode project
		/// </summary>
		public string FileRefGuid
		{
			get;
			private set;
		}
	}

	/// <summary>
	/// Represents a group of files shown in Xcode's project navigator as a folder
	/// </summary>
	internal class XcodeFileGroup
	{
		public XcodeFileGroup(string inName, string inPath, bool inIsReference)
		{
			GroupName = inName;
			GroupPath = inPath;
			GroupGuid = XcodeProjectFileGenerator.MakeXcodeGuid();
			IsReference = inIsReference;
		}

		public XcodeFileGroup(XcodeFileGroup other)
		{
			GroupName = other.GroupName;
			GroupPath = other.GroupPath;
			GroupGuid = other.GroupGuid;
			IsReference = other.IsReference;
			Files.AddRange(other.Files);
			foreach (string key in other.Children.Keys)
			{
				Children.Add(key, new XcodeFileGroup(other.Children[key]));
			}
		}

		public string GroupGuid;
		public string GroupName;
		public string GroupPath;
		public Dictionary<string, XcodeFileGroup> Children = [];
		public List<XcodeSourceFile> Files = [];
		public bool IsReference;
	}

	class XcconfigFile
	{
		public string Name;
		public string Guid;
		public FileReference FileRef;
		internal StringBuilder _text;

		public XcconfigFile(DirectoryReference xcodeProjectDirectory, UnrealTargetPlatform? platform, string configName)
		{
			Name = configName;
			FileRef = FileReference.Combine(xcodeProjectDirectory, "Xcconfigs" + (platform == null ? "" : platform.ToString()), $"{configName}.xcconfig");
			Guid = XcodeProjectFileGenerator.MakeXcodeGuid();
			_text = new StringBuilder();
		}

		public void AppendLine(string line)
		{
			_text.Append(line);
			_text.Append(ProjectFileGenerator.NewLine);
		}

		public void Write()
		{
			// write the file to disk
			DirectoryReference.CreateDirectory(FileRef.Directory);
			FileReference.WriteAllTextIfDifferent(FileRef, _text.ToString());
		}
	}

	class XcodeFileCollection
	{
		static readonly string[] s_resourceExtensions =
		[
			".xcassets",
			".icon",
			".storyboardc",
			".storyboard",
			".xcframework",
			".framework",
			".bundle",
			".lproj",
			".png",
			".xcprivacy",
			".plist",
			".bin",
			".wav",
			".aiff",
			".caff",
			// no extensions will be folders, like "cookeddata" that we want to copy as a resource
			"",
		];

		static readonly string[] s_sourceCodeExtensions =
		[
			".c",
			".cc",
			".cpp",
			".cxx",
			".m",
			".mm",
		];

		static readonly Dictionary<string, string> s_fileTypeMap = new()
		{
			{ ".c", "sourcecode.c.objc" },
			{ ".m", "sourcecode.c.objc" },
			{ ".cc", "sourcecode.cpp.objcpp" },
			{ ".cpp", "sourcecode.cpp.objcpp" },
			{ ".cxx", "sourcecode.cpp.objcpp" },
			{ ".mm", "sourcecode.cpp.objcpp" },
			{ ".h", "sourcecode.c.h" },
			{ ".hpp", "sourcecode.cpp.h" },
			{ ".inl", "sourcecode.c.h" },
			{ ".pch", "sourcecode.c.h" },
			{ ".framework", "wrapper.framework" },
			{ ".plist", "text.plist.xml" },
			{ ".png", "image.png" },
			{ ".icns", "image.icns" },
			{ ".xcassets", "folder.assetcatalog" },
			{ ".icon", "folder.iconcomposer.icon" },
			{ ".storyboardc", "wrapper.storyboardc" },
			{ ".storyboard", "file.storyboard" },
			{ ".xcframework", "wrapper.xcframework" },
			{ ".bundle", "\"wrapper.plug-in\"" },
			{ ".ush", "sourcecode.metal" },
			{ ".usf", "sourcecode.metal" }
		};

		const string FileTypeDefault = "file.txt";

		class ManualFileReference
		{
			public string Guid = XcodeProjectFileGenerator.MakeXcodeGuid();
			public string RelativePath = "";
			public string FileKey = "";
			public string FileType = "";
			public string SourceTree = "";
			public string GroupName = "";
		}

		// we need relative paths, so this is the directory that paths are relative to
		private readonly DirectoryReference _projectDirectory;

		// the location of the uproject file, or the engine directory for non-uproject projects
		public DirectoryReference RootDirectory;

		public string MainGroupGuid = "";
		//public string ProductRefGroupGuid = XcodeProjectFileGenerator.MakeXcodeGuid();

		internal Dictionary<string, XcodeFileGroup> _groups = [];
		internal Dictionary<XcodeSourceFile, Dictionary<UnrealTargetPlatform, FileReference>> _buildableFilesToResponseFile = [];
		internal List<Tuple<XcodeSourceFile, string>> _buildableResourceFiles = [];
		internal List<XcodeSourceFile> _allFiles = [];
		private readonly Dictionary<string, XcodeFileGroup> _groupsByAbsolutePath = [];

		private readonly List<ManualFileReference> _manualFiles = [];
		private readonly Dictionary<string, string> _guidsForGroups = [];

		public XcodeFileCollection(XcodeProjectFile projectFile)
		{
			_projectDirectory = projectFile.ProjectFilePath.Directory;
			RootDirectory = Unreal.EngineDirectory;
			SetUProjectLocation(projectFile.UnrealData.UProjectFileLocation);
		}

		public XcodeFileCollection(XcodeFileCollection other)
		{
			_projectDirectory = other._projectDirectory;
			RootDirectory = other.RootDirectory;
			MainGroupGuid = other.MainGroupGuid;
			_allFiles.AddRange(other._allFiles);
			_buildableResourceFiles.AddRange(other._buildableResourceFiles);
			_manualFiles.AddRange(other._manualFiles);

			_buildableFilesToResponseFile = new(other._buildableFilesToResponseFile);
			_guidsForGroups = new(other._guidsForGroups);

			foreach (string key in other._groups.Keys)
			{
				_groups.Add(key, new XcodeFileGroup(other._groups[key]));
			}
		}

		public void SetUProjectLocation(FileReference? uprojectLocation)
		{
			RootDirectory = uprojectLocation == null || (uprojectLocation.IsUnderDirectory(Unreal.EngineDirectory) && uprojectLocation.ContainsName("Programs", Unreal.EngineDirectory.FullName.Length))
				? (Unreal.EngineDirectory)
				: uprojectLocation!.Directory;
		}

		public void ProcessFile(XcodeSourceFile file, bool isForBuild, bool isFolder, string? groupName = null, string extraResourceSettings = "", Dictionary<DirectoryReference, int>? sourceToBuildFileMap = null)
		{
			// remember all buildable files
			if (isForBuild)
			{
				string fileExtension = file.Reference.GetExtension();

				if (IsSourceCode(fileExtension))
				{
					int buildFileOffset = 0;
					if (sourceToBuildFileMap != null)
					{
						buildFileOffset = GetBuildFileOffset(file.Reference.Directory, sourceToBuildFileMap, HasBuildFile);
					}

					if (buildFileOffset != NoBuildFileOffset)
					{
						// first find the build.cs file 
						// look if it contains any of the excluded names, and is so, don't include it
						bool isExtension = file.Reference.FullName.Contains("Extensions", StringComparison.Ordinal);
						if (isExtension || !s_excludedFolders.Any(x => file.Reference.ContainsName(x, buildFileOffset)))
						{
							// will fill in the response file later
							_buildableFilesToResponseFile[file] = [];
						}
					}
				}
				else if (IsResourceFile(fileExtension))
				{
					_buildableResourceFiles.Add(Tuple.Create(file, extraResourceSettings));
				}
			}

			if (groupName == null || groupName.Length > 0)
			{
				// group the files by path
				XcodeFileGroup? group = groupName == null ? FindGroupByAbsolutePath(file.Reference.Directory) : null;
				if (group != null)
				{
					_allFiles.Add(file);
					group.Files.Add(file);
				}
				else
				{
					groupName ??= (file.Reference.IsUnderDirectory(Unreal.EngineDirectory) ? "EngineReferences" : "ExternalReferences");
					if (isFolder)
					{
						AddFolderReference(file.FileRefGuid, file.Reference.MakeRelativeTo(_projectDirectory), groupName);
					}
					else
					{
						AddFileReference(file.FileRefGuid, file.Reference.FullName, GetFileKey(file.Reference.GetExtension()), GetFileType(file.Reference.GetExtension()), "<absolute>", groupName);
					}
				}
			}
		}

		/// <summary>
		/// The project needs to point to the product group, so we expose the Guid here
		/// </summary>
		/// <returns></returns>
		public string GetProductGroupGuid()
		{
			return _guidsForGroups["Products"];
		}

		public void AddFileReference(string guid, string relativePath, string fileKey, string fileType, string sourceTree/*="SOURCE_ROOT"*/, string groupName)
		{
			_manualFiles.Add(new ManualFileReference()
			{
				Guid = guid,
				RelativePath = relativePath,
				FileKey = fileKey,
				FileType = fileType,
				SourceTree = sourceTree.StartsWith('<') ? $"\"{sourceTree}\"" : sourceTree,
				GroupName = groupName,
			});

			// make sure each unique group has a guid
			if (!_guidsForGroups.ContainsKey(groupName))
			{
				_guidsForGroups[groupName] = XcodeProjectFileGenerator.MakeXcodeGuid();
			}
		}

		public void AddFolderReference(string guid, string relativePath, string groupName)
		{
			_manualFiles.Add(new ManualFileReference()
			{
				Guid = guid,
				RelativePath = relativePath,
				FileKey = "lastKnownFileType",
				FileType = "folder",
				SourceTree = "\"<group>\"",
				GroupName = groupName,
			});

			// make sure each unique group has a guid
			if (!_guidsForGroups.ContainsKey(groupName))
			{
				_guidsForGroups[groupName] = XcodeProjectFileGenerator.MakeXcodeGuid();
			}
		}

		public void Write(StringBuilder content, UnrealTargetPlatform? platform)
		{
			content.WriteLine("/* Begin PBXBuildFile section */");
			if (platform == null)
			{
				// Shared platform project should only index for Mac
				platform = UnrealTargetPlatform.Mac;
			}
			foreach (KeyValuePair<XcodeSourceFile, Dictionary<UnrealTargetPlatform, FileReference>> pair in _buildableFilesToResponseFile)
			{
				string compileFlags = "";
				if (pair.Value.Count > 0)
				{
					if (pair.Value.TryGetValue(platform.Value, out FileReference? responseFile))
					{
						compileFlags = $" settings = {{COMPILER_FLAGS = \"@{responseFile.FullName}\"; }};";
					}
					else if (pair.Value.TryGetValue(UnrealTargetPlatform.Mac, out FileReference? macResponseFile))
					{
						// We don't have the correct response file for this platform, fall back to use the Mac version
						compileFlags = $" settings = {{COMPILER_FLAGS = \"@{macResponseFile.FullName}\"; }};";
					}
				}
				
				content.WriteLine($"\t\t{pair.Key.FileGuid} = {{isa = PBXBuildFile; fileRef = {pair.Key.FileRefGuid};{compileFlags} }}; /* {pair.Key.Reference.GetFileName()} */");
			}
			foreach (Tuple<XcodeSourceFile, string> resource in _buildableResourceFiles)
			{
				XcodeSourceFile file = resource.Item1;
				string extraSettings = resource.Item2;
				content.WriteLine($"\t\t{file.FileGuid} = {{isa = PBXBuildFile; fileRef = {file.FileRefGuid}; {extraSettings}}}; /* {file.Reference.GetFileName()} */");
			}
			content.WriteLine("/* End PBXBuildFile section */");
			content.WriteLine();

			content.WriteLine("/* Begin PBXFileReference section */");
			foreach (XcodeSourceFile file in _allFiles)
			{
				string fileName = file.Reference.GetFileName();
				string fileExtension = Path.GetExtension(fileName);
				string fileType = GetFileType(fileExtension);
				string fileKey = GetFileKey(fileExtension);
				string relativePath = Utils.CleanDirectorySeparators(file.Reference.MakeRelativeTo(_projectDirectory), '/');
				string sourceTree = "SOURCE_ROOT";

				if (fileName.Contains("UserNotifications.framework", StringComparison.Ordinal))
				{
					sourceTree = "DEVELOPER_DIR";
					relativePath = file.Reference.FullName;
				}
				content.WriteLine($"\t\t{file.FileRefGuid} = {{isa = PBXFileReference; {fileKey} = {fileType}; name = \"{fileName}\"; path = \"{relativePath}\"; sourceTree = {sourceTree}; }};");
			}
			foreach (ManualFileReference file in _manualFiles)
			{
				string fileName = Path.GetFileName(file.RelativePath);
				if (fileName.Contains("UserNotifications.framework", StringComparison.Ordinal))
				{
					file.SourceTree = "PLATFORM_DEVELOPER_SDK_DIR";
					file.RelativePath = "iPhoneOS.sdk/System/Library/Frameworks/UserNotifications.framework";
				}
				content.WriteLine($"\t\t{file.Guid} = {{isa = PBXFileReference; {file.FileKey} = {file.FileType}; name = \"{fileName}\"; path = \"{file.RelativePath}\"; sourceTree = {file.SourceTree}; }};");
			}
			content.WriteLine("/* End PBXFileReference section */");
			content.WriteLine();

			WriteGroups(content);
		}

		private void WriteGroups(StringBuilder content)
		{
			XcodeFileGroup? rootGroup = FindRootFileGroup(_groups);
			if (rootGroup == null)
			{
				return;
			}

			string xcconfigsRefGroupGuid = XcodeProjectFileGenerator.MakeXcodeGuid();

			content.WriteLine("/* Begin PBXGroup section */");

			// write main/root group and it's children (adding the manual groups to the main group, which is the true param here0
			WriteGroup(content, rootGroup, isRootGroup: true);

			// write some manual groups
			foreach (KeyValuePair<string, string> pair in _guidsForGroups)
			{
				content.WriteLine($"\t\t{pair.Value} /* {pair.Key} */ = {{");
				content.WriteLine("\t\t\tisa = PBXGroup;");
				content.WriteLine("\t\t\tchildren = (");
				foreach (ManualFileReference manualFile in _manualFiles.Where(x => x.GroupName == pair.Key))
				{
					content.WriteLine($"\t\t\t\t{manualFile.Guid} /* {Path.GetFileName(manualFile.RelativePath)} */,");
				}
				content.WriteLine("\t\t\t);");
				content.WriteLine($"\t\t\tname = {pair.Key};");
				content.WriteLine("\t\t\tsourceTree = \"<group>\";");
				content.WriteLine("\t\t};");

			}

			content.WriteLine("/* End PBXGroup section */");
		}

		private void WriteGroup(StringBuilder content, XcodeFileGroup group, bool isRootGroup)
		{
			if (!group.IsReference)
			{
				content.WriteLine($"\t\t{group.GroupGuid} = {{");
				content.WriteLine("\t\t\tisa = PBXGroup;");
				content.WriteLine("\t\t\tchildren = (");
				foreach (XcodeFileGroup childGroup in group.Children.Values)
				{
					content.WriteLine($"\t\t\t\t{childGroup.GroupGuid} /* {childGroup.GroupName} */,");
				}
				foreach (XcodeSourceFile file in group.Files)
				{
					content.WriteLine($"\t\t\t\t{file.FileRefGuid} /* {file.Reference.GetFileName()} */,");
				}

				if (isRootGroup)
				{
					foreach (KeyValuePair<string, string> pair in _guidsForGroups)
					{
						content.WriteLine($"\t\t\t\t{pair.Value} /* {pair.Key} */,");
					}
				}
				content.WriteLine("\t\t\t);");
				if (!isRootGroup)
				{
					content.WriteLine("\t\t\tname = \"" + group.GroupName + "\";");
					content.WriteLine("\t\t\tpath = \"" + group.GroupPath + "\";");
					content.WriteLine("\t\t\tsourceTree = \"<absolute>\";");
				}
				else
				{
					content.WriteLine("\t\t\tsourceTree = \"<group>\";");
				}
				content.WriteLine("\t\t};");

				foreach (XcodeFileGroup childGroup in group.Children.Values)
				{
					WriteGroup(content, childGroup, isRootGroup: false);
				}
			}
		}

		public static string GetRootGroupGuid(Dictionary<string, XcodeFileGroup> groupsDict, FileSystemReference projectFile)
		{
			XcodeFileGroup? rootGroup = FindRootFileGroup(groupsDict);
			if (rootGroup == null)
			{
				throw new BuildException($"The project '{projectFile}' had no root group, no files have been added");
			}
			return rootGroup.GroupGuid;
		}

		private static XcodeFileGroup? FindRootFileGroup(Dictionary<string, XcodeFileGroup> groupsDict)
		{
			foreach (XcodeFileGroup group in groupsDict.Values)
			{
				if (group.Children.Count > 1 || group.Files.Count > 0)
				{
					return group;
				}
				else
				{
					XcodeFileGroup? found = FindRootFileGroup(group.Children);
					if (found != null)
					{
						return found;
					}
				}
			}
			return null;
		}

		/// <summary>
		/// Gets Xcode file type based on its extension
		/// </summary>
		internal static string GetFileType(string extension)
		{
			string? fileType;
			if (s_fileTypeMap.TryGetValue(extension, out fileType))
			{
				return fileType;
			}
			return FileTypeDefault;
		}

		// most types Xcode wants as explicitFileType, but some want lastKnownFileType
		internal static string GetFileKey(string extension)
		{
			switch (extension)
			{
				case ".storyboard":
				case ".bundle":
					return "lastKnownFileType";
				default:
					return "explicitFileType";
			}
		}
		/// <summary>
		/// Returns true if Extension is a known extension for files containing source code
		/// </summary>
		internal static bool IsSourceCode(string extension)
		{
			return s_sourceCodeExtensions.Contains(extension);
		}

		/// <summary>
		/// Returns true if Extension is a known extension for files containing resource data
		/// </summary>
		internal static bool IsResourceFile(string extension)
		{
			return s_resourceExtensions.Contains(extension);
		}

		/// <summary>
		/// The build file offset of a directory that has no *.Build.cs file in it or above it
		/// </summary>
		internal const int NoBuildFileOffset = -1;

		/// <summary>
		/// Gets the length of the full name of the nearest directory at or above a directory that holds a *.Build.cs file
		/// </summary>
		/// <param name="directory">The directory of a source file</param>
		/// <param name="directoryToOffset">The offsets of the directories that earlier walks visited</param>
		/// <param name="hasBuildFile">Returns whether a directory holds a *.Build.cs file</param>
		/// <returns>The length, or NoBuildFileOffset when no directory up to the root holds one</returns>
		internal static int GetBuildFileOffset(DirectoryReference directory, Dictionary<DirectoryReference, int> directoryToOffset, Func<DirectoryReference, bool> hasBuildFile)
		{
			List<DirectoryReference> visited = [];
			int offset = NoBuildFileOffset;
			for (DirectoryReference? current = directory; current != null; current = current.ParentDirectory)
			{
				if (directoryToOffset.TryGetValue(current, out int knownOffset))
				{
					offset = knownOffset;
					break;
				}

				visited.Add(current);
				if (hasBuildFile(current))
				{
					offset = current.FullName.Length;
					break;
				}
			}

			foreach (DirectoryReference visitedDirectory in visited)
			{
				directoryToOffset[visitedDirectory] = offset;
			}
			return offset;
		}

		/// <summary>
		/// Returns whether a directory holds a *.Build.cs file
		/// </summary>
		/// <param name="directory">The directory</param>
		/// <returns>True if the directory holds at least one *.Build.cs file</returns>
		private static bool HasBuildFile(DirectoryReference directory) => DirectoryReference.EnumerateFiles(directory, "*.Build.cs").Any();

		/// <summary>
		/// Cache the folders excluded by Mac
		/// </summary>
		static readonly string[] s_excludedFolders = PlatformExports.GetExcludedFolderNames(UnrealTargetPlatform.Mac);

		/// <summary>
		/// Returns a project navigator group to which the file should belong based on its path.
		/// Creates a group tree if it doesn't exist yet.
		/// </summary>
		internal XcodeFileGroup? FindGroupByAbsolutePath(DirectoryReference directoryPath)
		{
			string absolutePath = directoryPath.FullName;
			if (_groupsByAbsolutePath.TryGetValue(absolutePath, out XcodeFileGroup? knownGroup))
			{
				return knownGroup;
			}

			string[] parts = absolutePath.Split(Path.DirectorySeparatorChar);
			string currentPath = "/";
			Dictionary<string, XcodeFileGroup> currentSubGroups = _groups;

			for (int index = 1; index < parts.Length; ++index)
			{
				string part = parts[index];

				if (currentPath.Length > 1)
				{
					currentPath += Path.DirectorySeparatorChar;
				}

				currentPath += part;

				XcodeFileGroup currentGroup;
				if (!currentSubGroups.TryGetValue(currentPath, out XcodeFileGroup? value))
				{
					// we only want files under the project/engine dir, we have to make external references to other files, otherwise the grouping gets all broken
					if (!directoryPath.IsUnderDirectory(RootDirectory))
					{
						return null;
					}

					currentGroup = new XcodeFileGroup(Path.GetFileName(currentPath), currentPath, GetFileType(Path.GetExtension(currentPath)).StartsWith("folder", StringComparison.Ordinal));
					if (_groups.Count == 0)
					{
						MainGroupGuid = currentGroup.GroupGuid;
					}
					currentSubGroups.Add(currentPath, currentGroup);
				}
				else
				{
					currentGroup = value;
				}

				if (currentPath == absolutePath)
				{
					_groupsByAbsolutePath.Add(absolutePath, currentGroup);
					return currentGroup;
				}

				currentSubGroups = currentGroup.Children;
			}

			return null;
		}

		/// <summary>
		/// Convert all paths to Apple/Unix format (with forward slashes)
		/// </summary>
		/// <param name="inPath">The path to convert</param>
		/// <returns>The normalized path</returns>
		internal static string ConvertPath(string inPath)
		{
			return inPath.Replace("\\", "/", StringComparison.Ordinal);
		}
	}
}
