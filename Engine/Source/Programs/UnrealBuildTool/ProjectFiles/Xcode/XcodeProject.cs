// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Concurrent;
using System.Diagnostics;
using System.Text;
using System.Text.Json;
using EpicGames.Core;
using Microsoft.Extensions.Logging;
using UnrealBuildBase;

/*****

Here's how this works:

  * An XcodeProjectFile (subclass of generic ProjectFile class) is created, along with it - UnrealData and XcodeFileCollection objects are made
  * High level code calls AddModuleForIntelliSense() which this code will use to cache information about the Modules in the project (including build settings, etc)
    * These are used to determine what source files can be indexed together (we use native xcode code compilation for indexing, so we make compiling successful for best index)
    * A few #defines are removed or modified (FOO_API, etc) which would otherwise make every module a separate target
  * High level code then calls WriteProjectFile() which is the meat of all this
  * This code then creates a hierarchy/reference-chain of xcode project nodes (an xcode project is basically a series of Guid/object pairs that reference each other)
  * Then each node writes itself into the project file that is saved to disk

.xcconfig files:
  * We also now use Xcconfig files for all of the build settings, instead of jamming them into the xcode project file itself
  * This makes it easier to see the various settings (you can also see them in the Xcode UI as before, but now with more read-only columns - they must be set via editing the file)
  * The files are in the Xcode file browsing pane, in the an Xcconfigs folder under each project
  * The files are:
    * _Project - settings apply to all targets in the projectapplies to all targets), one for each configuration (Debug, Development Editor, etc) which applies to all targets
    * _Debug/_DevelopmentEditor, etc - applies to all targets when building in that configuration
    * _Run - applies to the native run project, which does no compiling
    * _Index/SubIndex0, etc - applies when Indexing, which uses native Xcode compiling (these will include #defines from UBT, etc)
  * There is currently no _Build xcconfig file since it's a makefile project and has no build setting needs


Known issues:
  * No PBXFrameworksBuildPhase nodes are made
 
Future ideas:
  * I have started working on a Template project that we merge Build/Index targets into, which will allow a licensee to setup codesigning, add extensions, etc. 
  * Always make a final build xcodeproj from UBT for handling the codesigning/extensions/frameworks
  * Allow for non-conflicting #defines to share SubIndex targets, hopefully will greatly reduce the sub targets in UE5

**/

namespace UnrealBuildTool.XcodeProjectXcconfig
{
	class UnrealBuildConfig
	{
		public UnrealBuildConfig(string inDisplayName, string inBuildTarget, string inExeName, ProjectTarget? inProjectTarget, UnrealTargetConfiguration inBuildConfig, DirectoryReference inRootDirectory)
		{
			DisplayName = inDisplayName;
			BuildTarget = inBuildTarget;
			ExeName = inExeName;
			ProjectTarget = inProjectTarget;
			BuildConfig = inBuildConfig;
			RootDirectory = inRootDirectory;

			if (BuildTarget != ProjectTarget?.Name)
			{
				throw new BuildException($"Name exepcted to match - {BuildTarget} != {ProjectTarget?.Name}");
			}
		}

		public string DisplayName;
		public string BuildTarget;
		public string ExeName;
		public ProjectTarget? ProjectTarget;
		public UnrealTargetConfiguration BuildConfig;
		public DirectoryReference RootDirectory;

		public bool SupportsMac => Supports(UnrealTargetPlatform.Mac);
		public bool SupportsIOS => Supports(UnrealTargetPlatform.IOS);
		public bool SupportsTVOS => Supports(UnrealTargetPlatform.TVOS);
		public bool SupportsVisionOS => Supports(UnrealTargetPlatform.VisionOS);
		public bool Supports(UnrealTargetPlatform? platform)
		{
			return UnrealData.Supports(platform) && (ProjectTarget == null || platform == null || ProjectTarget.SupportedPlatforms.Contains((UnrealTargetPlatform)platform));
		}
	};

	class UnrealBatchedFiles
	{
		// build settings that cause uniqueness
		public IEnumerable<string>? ForceIncludeFiles = null;
		// @todo can we actually use this effectively with indexing other than fotced include?
		public FileReference? PCHFile = null;
		public bool EnableRTTI = false;

		// union of settings for all modules
		public HashSet<string> AllDefines = ["__INTELLISENSE__", "MONOLITHIC_BUILD=1"];
		public HashSet<string> AllUndefines = [];
		public HashSet<DirectoryReference> SystemIncludePaths = [];
		public HashSet<DirectoryReference> UserIncludePaths = [];

		public List<XcodeSourceFile> Files = [];
		public UEBuildModuleCPP Module;

		public FileReference ResponseFile;

		public UnrealBatchedFiles(UnrealData unrealData, int index, UEBuildModuleCPP module)
		{
			Module = module;
			ResponseFile = FileReference.Combine(unrealData.XcodeProjectFileLocation.ParentDirectory!, "ResponseFiles", module.Rules.Target.Platform.ToString(), $"{unrealData.ProductName}{index}.response");
		}

		public void GenerateResponseFile()
		{
			StringBuilder responseFileContents = new();
			responseFileContents.Append("-std=c++20 ");
			responseFileContents.Append("-isystem");
			responseFileContents.AppendJoin(" -isystem", SystemIncludePaths.Select(x => x.FullName.Contains(' ', StringComparison.Ordinal) ? $"\"{x.FullName}\"" : x.FullName));
			responseFileContents.Append(" -I");
			responseFileContents.AppendJoin(" -I", UserIncludePaths.Select(x => x.FullName.Contains(' ', StringComparison.Ordinal) ? $"\"{x.FullName}\"" : x.FullName));
			if (ForceIncludeFiles != null)
			{
				responseFileContents.Append(" -include ");
				responseFileContents.AppendJoin(" -include ", ForceIncludeFiles.Select(x => x.Contains(' ', StringComparison.Ordinal) ? $"\"{x}\"" : x));
			}
			responseFileContents.Append(" -D");
			responseFileContents.AppendJoin(" -D", AllDefines.Select(x => x.Contains(' ', StringComparison.Ordinal) ? $"\"{x}\"" : x));
			if (AllUndefines.Count > 0)
			{
				responseFileContents.Append(" -U");
				responseFileContents.AppendJoin(" -U", AllUndefines.Select(x => x.Contains(' ', StringComparison.Ordinal) ? $"\"{x}\"" : x));
			}

			if (PCHFile != null)
			{
				responseFileContents.Append($" -include {PCHFile.FullName}");
			}

			responseFileContents.Append(EnableRTTI ? " -frtti" : " -fno-rtti");

			DirectoryReference.CreateDirectory(ResponseFile.Directory);
			FileReference.WriteAllText(ResponseFile, responseFileContents.ToString());
		}
	}

	/// <summary>
	/// Finds the batch of a source file among the batches of one platform: the first batch whose module contains the file
	/// </summary>
	class UnrealBatchedFilesLookup
	{
		private readonly List<UnrealBatchedFiles> _batches;
		private readonly Dictionary<DirectoryReference, int> _directoryToFirstBatchIndex = [];
		private readonly Dictionary<DirectoryReference, int> _sourceDirectoryToBatchIndex = [];

		/// <summary>
		/// Creates the lookup of the batches of one platform
		/// </summary>
		/// <param name="batches">The batches in their order</param>
		public UnrealBatchedFilesLookup(List<UnrealBatchedFiles> batches)
		{
			_batches = batches;
			for (int index = 0; index < batches.Count; index++)
			{
				UEBuildModuleCPP module = batches[index].Module;
				foreach (DirectoryItem moduleDirectory in module.ModuleDirectories)
				{
					_directoryToFirstBatchIndex.TryAdd(moduleDirectory.Location, index);
				}
				if (module.GeneratedCodeDirectory != null)
				{
					_directoryToFirstBatchIndex.TryAdd(module.GeneratedCodeDirectory, index);
				}
			}
		}

		/// <summary>
		/// Finds the batch of a file
		/// </summary>
		/// <param name="file">The file</param>
		/// <returns>The first batch whose module contains the file, or null</returns>
		public UnrealBatchedFiles? Find(FileReference file)
		{
			DirectoryReference directory = file.Directory;
			if (!_sourceDirectoryToBatchIndex.TryGetValue(directory, out int batchIndex))
			{
				batchIndex = -1;
				for (DirectoryReference? current = directory; current != null; current = current.ParentDirectory)
				{
					if (_directoryToFirstBatchIndex.TryGetValue(current, out int index) && (batchIndex == -1 || index < batchIndex))
					{
						batchIndex = index;
					}
				}
				_sourceDirectoryToBatchIndex.Add(directory, batchIndex);
			}
			return batchIndex == -1 ? null : _batches[batchIndex];
		}
	}

	enum MetadataPlatform
	{
		MacEditor,
		Mac,
		IOS,
	}

	enum MetadataMode
	{
		Unset = -1,
		UsePremade,
		UpdateTemplate,
	}

	class MetadataItem
	{
		public MetadataMode Mode = MetadataMode.Unset;
		public FileReference? File = null;
		public string? XcodeProjectRelative = null;

		//public Metadata(MetadataMode Mode, FileReference File, DirectoryReference XcodeProjectFile)
		//{
		//	this.Mode = Mode;
		//	this.File = File;
		//	XcodeProjectRelative = File.MakeRelativeTo(XcodeProjectFile.ParentDirectory!);
		//}

		// Location: Can be key of setting entry in .ini, or the full file path
		// CopyFromFolderIfNotFound: If the file at "Location" does not exist, try to copy the same named file from this folder
		public MetadataItem(DirectoryReference productDirectory, DirectoryReference xcodeProject, ConfigHierarchy ini, string location, MetadataMode inMode, DirectoryReference? copyFromFolderIfNotFound)
		{
			// no extension means it's a .ini entry
			if (Path.GetExtension(location).Length == 0)
			{
				string? fileLocation;
				if (ini.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", location, out fileLocation) && fileLocation.Length > 0)
				{
					File = AppleExports.ConvertFilePath(productDirectory, fileLocation);
				}
			}
			else
			{
				File = new FileReference(location);
			}

			if (File != null)
			{
				// Copy from source location if no such file exist
				// Except UBTGenerated, they will be generated during UBT runs
				if (!FileReference.Exists(File) && !File.ContainsName("UBTGenerated", 0) && copyFromFolderIfNotFound != null)
				{
					FileReference sourceFile = FileReference.Combine(copyFromFolderIfNotFound, File.GetFileName());
					if (FileReference.Exists(sourceFile))
					{
						DirectoryReference.CreateDirectory(File.Directory);
						try
						{
							FileReference.Copy(sourceFile, File, false);
						}
						catch (System.IO.IOException ex)
						{
							if (ex.Message.Contains("already exists", StringComparison.Ordinal))
							{
								// Some other thread is probably copying the same file, ignore
							}
							else
							{
								throw;
							}
						}
					}
				}
			}

			if (File != null && (File.ContainsName("UBTGenerated", 0) || FileReference.Exists(File)))
			{
				// We found a valid metadata file
				Mode = inMode;
				XcodeProjectRelative = File.MakeRelativeTo(xcodeProject.ParentDirectory!);
			}
			else
			{
				// Either key is missing, or file is missing
				Mode = MetadataMode.Unset;
			}
		}
	}

	class Metadata
	{
		public Dictionary<MetadataPlatform, MetadataItem> PlistFiles = [];
		public Dictionary<MetadataPlatform, MetadataItem> EntitlementsFiles = [];
		public Dictionary<MetadataPlatform, MetadataItem> ShippingEntitlementsFiles = [];
		public Dictionary<MetadataPlatform, MetadataItem> ProjectPrivacyInfoFiles = [];

		public Metadata(DirectoryReference productDirectory, DirectoryReference xcodeProject, ConfigHierarchy ini, bool supportsMac, bool supportsIOSOrTVOS)
		{
			if (supportsMac)
			{
				DirectoryReference resourceFolder = DirectoryReference.Combine(Unreal.EngineDirectory, "Build/Mac/Resources/");
	
				// All editor use template plist which is just a copy of default info.plist, user should not need to modify or change this
				// TEMP: currently cooked editor (e.g. QAGCookedEditor) uses this hardcoded file too, we should find a way to expose this in Game/Config/DefaultEngine.ini
				PlistFiles[MetadataPlatform.MacEditor] = new MetadataItem(productDirectory, xcodeProject, ini,
					Unreal.EngineDirectory.FullName + "/Intermediate/Build/Mac/Resources/Info-Editor.Template.plist",
					MetadataMode.UpdateTemplate,
					resourceFolder);

				if (productDirectory == Unreal.EngineDirectory)
				{
					// Engine dir is the same as Product dir, meaning no uproject (UnrealGame.app)
					// Don't use ini value in this case, since ini value points at /Game/, use this hardcoded location instead
					PlistFiles[MetadataPlatform.Mac] = new MetadataItem(productDirectory, xcodeProject, ini,
						Unreal.EngineDirectory.FullName + "/Intermediate/Build/Mac/Resources/Info.Template.plist",
						MetadataMode.UpdateTemplate,
						resourceFolder);
				}
				else
				{
					// E.g. QAGame.app
					// Try Premade first
					PlistFiles[MetadataPlatform.Mac] = new MetadataItem(productDirectory, xcodeProject, ini,
						"PremadeMacPlist",
						MetadataMode.UsePremade,
						resourceFolder);
					if (PlistFiles[MetadataPlatform.Mac].Mode == MetadataMode.Unset)
					{
						// Premade not found, try Template
						PlistFiles[MetadataPlatform.Mac] = new MetadataItem(productDirectory, xcodeProject, ini,
						"TemplateMacPlist",
						MetadataMode.UpdateTemplate,
						resourceFolder);
					}

					ProjectPrivacyInfoFiles[MetadataPlatform.Mac] = new MetadataItem(productDirectory, xcodeProject, ini,
						"AdditionalPrivacyInfoMac",
						MetadataMode.UsePremade,
						null);
				}

				EntitlementsFiles[MetadataPlatform.MacEditor] = new MetadataItem(productDirectory, xcodeProject, ini,
					"PremadeMacEditorEntitlements",
					MetadataMode.UsePremade,
					resourceFolder);
				EntitlementsFiles[MetadataPlatform.Mac] = new MetadataItem(productDirectory, xcodeProject, ini,
					"PremadeMacEntitlements",
					MetadataMode.UsePremade,
					resourceFolder);
				ShippingEntitlementsFiles[MetadataPlatform.MacEditor] = new MetadataItem(productDirectory, xcodeProject, ini,
					"ShippingSpecificMacEditorEntitlements",
					MetadataMode.UsePremade,
					resourceFolder);
				ShippingEntitlementsFiles[MetadataPlatform.Mac] = new MetadataItem(productDirectory, xcodeProject, ini,
					"ShippingSpecificMacEntitlements",
					MetadataMode.UsePremade,
					resourceFolder);
			}
			if (supportsIOSOrTVOS)
			{
				DirectoryReference resourceFolder = DirectoryReference.Combine(Unreal.EngineDirectory, "Build/IOS/Resources/");

				// Try Premade first
				PlistFiles[MetadataPlatform.IOS] = new MetadataItem(productDirectory, xcodeProject, ini,
					"PremadeIOSPlist",
					MetadataMode.UsePremade,
					resourceFolder);
				if (PlistFiles[MetadataPlatform.IOS].Mode == MetadataMode.Unset)
				{
					// Premade not found, try Template
					PlistFiles[MetadataPlatform.IOS] = new MetadataItem(productDirectory, xcodeProject, ini,
						"TemplateIOSPlist",
						MetadataMode.UpdateTemplate,
						resourceFolder);
				}

				if (productDirectory != Unreal.EngineDirectory)
				{
					ProjectPrivacyInfoFiles[MetadataPlatform.IOS] = new MetadataItem(productDirectory, xcodeProject, ini,
						"AdditionalPrivacyInfoIOS",
						MetadataMode.UsePremade,
						null);
				}

				EntitlementsFiles[MetadataPlatform.IOS] = new MetadataItem(productDirectory, xcodeProject, ini,
					"PremadeIOSEntitlements",
					MetadataMode.UsePremade,
					resourceFolder);
				ShippingEntitlementsFiles[MetadataPlatform.IOS] = new MetadataItem(productDirectory, xcodeProject, ini,
					"ShippingSpecificIOSEntitlements",
					MetadataMode.UsePremade,
					resourceFolder);
			}
		}
	}

	class UnrealData
	{
		public bool IsStubProject;
		public bool IsForeignProject;
		public bool MakeProjectPerTarget;
		public bool IsContentOnlyProject;

		public TargetRules TargetRules => _targetRules!;
		bool _isAppBundle;

		public bool UseAutomaticSigning = false;
		public bool IsMergingProjects = false;
		public bool WriteCodeSigningSettings = true;

		public Metadata? Metadata;

		public List<UnrealBuildConfig> AllConfigs = [];

		public Dictionary<UnrealTargetPlatform, List<UnrealBatchedFiles>> BatchedFiles = [];

		public List<string> ExtraPreBuildScriptLines = [];

		public FileReference? UProjectFileLocation = null;
		public DirectoryReference XcodeProjectFileLocation;
		public DirectoryReference ProductDirectory;
		public DirectoryReference? ConfigDirectory = null;

		// settings read from project configs
		public IOSProjectSettings? IOSProjectSettings;
		public IOSProjectSettings? TVOSProjectSettings;
		public IOSProjectSettings? VisionOSProjectSettings;

		// Name of the product (usually the project name, but UE5.xcodeproj is actually UnrealGame product)
		public string ProductName;

		// Name of the xcode project
		public string XcodeProjectName;

		// Display name, can be overridden from commandline
		public string DisplayName;

		/// <summary>
		///  Used to mark the project for distribution (some platforms require this)
		/// </summary>
		public bool ForDistribution = false;

		/// <summary>
		///  Used to force not using the entitlements
		/// </summary>
		public bool NoEntitlements = false;

		/// <summary>
		/// Override for bundle identifier
		/// </summary>
		public string BundleIdentifier = "";

		/// <summary>
		/// Override AppName
		/// </summary>
		public string AppName = "";

		/// <summary>
		/// Architectures supported for iOS
		/// </summary>
		public string[] SupportedIOSArchitectures = ["arm64"];

		/// <summary>
		/// UBT logger object
		/// </summary>
		public ILogger? Logger;

		private XcodeProjectFile? _projectFile;
		private TargetRules? _targetRules;
		private readonly Dictionary<UEBuildModuleCPP, UnrealBatchedFiles> _moduleToBatch = new(ReferenceEqualityComparer.Instance);

		public static bool SupportsMac => Supports(UnrealTargetPlatform.Mac);
		public static bool SupportsIOS => Supports(UnrealTargetPlatform.IOS);
		public static bool SupportsTVOS => Supports(UnrealTargetPlatform.TVOS);
		public static bool SupportsVisionOS => Supports(UnrealTargetPlatform.VisionOS);
		public static bool Supports(UnrealTargetPlatform? platform)
		{
			return platform == null || XcodeProjectFileGenerator.XcodePlatforms.Contains((UnrealTargetPlatform)platform);
		}

		public bool IsAppBundle(UnrealTargetPlatform platform)
		{
			if (platform != UnrealTargetPlatform.Mac)
			{
				// mobile always need app bundles
				return true;
			}
			return _isAppBundle;
		}

		public UnrealData(FileReference xcodeProjectFileLocation, bool isForDistribution, bool forceNoEntitlements, string bundleID, string appName, bool makeProjectPerTarget)
		{
			// the .xcodeproj is actually a directory
			XcodeProjectFileLocation = new DirectoryReference(xcodeProjectFileLocation.FullName);
			// default to engine director, will be fixed in Initialize if needed
			ProductDirectory = Unreal.EngineDirectory;
			XcodeProjectName = ProductName = xcodeProjectFileLocation.GetFileNameWithoutAnyExtensions();
			if (ProductName == "UE")
			{
				ProductName = "UnrealGame";
			}

			MakeProjectPerTarget = makeProjectPerTarget;
			ForDistribution = isForDistribution;
			NoEntitlements = forceNoEntitlements;
			BundleIdentifier = bundleID;
			DisplayName = String.IsNullOrEmpty(appName) ? "$(UE_PRODUCT_NAME)" : appName;
		}

		public void InitializeUProjectFileLocation(XcodeProjectFile projectFile)
		{
			if (UProjectFileLocation != null)
			{
				return;
			}

			// find a uproject file (UE5 target won't have one)
			foreach (Project target in projectFile.ProjectTargets)
			{
				if (target.UnrealProjectFilePath != null)
				{
					UProjectFileLocation = target.UnrealProjectFilePath;
					break;
				}
			}

			if (projectFile.IsContentOnlyProject && XcodeProjectFileGenerator.Current?.OnlyGameProject != null &&
				XcodeProjectFileGenerator.Current.OnlyGameProject.IsUnderDirectory(projectFile.BaseDir))
			{
				UProjectFileLocation = XcodeProjectFileGenerator.Current.OnlyGameProject;
			}

			// now that we have a UProject file (or not), update the FileCollection RootDirectory to point to it
			projectFile.FileCollection.SetUProjectLocation(UProjectFileLocation);

			return;
		}

		public bool Initialize(XcodeProjectFile projectFile, List<UnrealTargetConfiguration> configurations, ILogger logger)
		{
			_projectFile = projectFile;
			IsForeignProject = projectFile.IsForeignProject;
			IsStubProject = projectFile.IsStubProject;
			IsContentOnlyProject = projectFile.IsContentOnlyProject;
			Logger = logger;

			InitializeUProjectFileLocation(projectFile);

			// make sure ProjectDir is something good
			if (UProjectFileLocation != null)
			{
				ProductDirectory = UProjectFileLocation.Directory;
				ConfigDirectory = ProductDirectory;
			}
			else if (projectFile.ProjectTargets[0].TargetRules!.Type == TargetType.Program)
			{
				// if a Programs directory under Source has a Resources directory, then use it as the Product directory - if it doesn't have 
				// a Resources dir, then go up outside of Source and then into Programs (where .ini files are, etc)
				bool setProductDirectory = true;
				if (DirectoryReference.Exists(DirectoryReference.Combine(projectFile.BaseDir, "Resources")))
				{
					ProductDirectory = projectFile.BaseDir;
					// don't set the ProductDirectory, only the ConfigDirectory, below
					setProductDirectory = false;
				}

				DirectoryReference? programFinder = DirectoryReference.Combine(projectFile.BaseDir);
				while (programFinder != null && !String.Equals(programFinder.GetDirectoryName(), "Source", StringComparison.OrdinalIgnoreCase))
				{
					programFinder = programFinder.ParentDirectory;
				}
				// we are now at Source directory, go up one more, then into Programs, and finally the "project" directory
				if (programFinder != null)
				{
					programFinder = DirectoryReference.Combine(programFinder, "../Programs", ProductName);
					// if it exists, we have a ProductDir we can use for plists, icons, etc
					if (DirectoryReference.Exists(programFinder))
					{
						if (setProductDirectory)
						{
							ProductDirectory = programFinder;
						}
						ConfigDirectory = programFinder;
					}
				}
			}

			// setup BundleIdentifier from ini file (if there's a specified plist file with one, that will override this)
			if (String.IsNullOrEmpty(BundleIdentifier))
			{
				ConfigHierarchy ini = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, ConfigDirectory, UnrealTargetPlatform.Mac);
				ini.GetString($"/Script/MacTargetPlatform.XcodeProjectSettings", "BundleIdentifier", out BundleIdentifier);
			}
			if (String.IsNullOrEmpty(BundleIdentifier))
			{
				BundleIdentifier = "$(UE_SIGNING_PREFIX).$(UE_PRODUCT_NAME_STRIPPED)";
			}

			InitializeMetadata();

			// Figure out all the desired configurations on the unreal side
			AllConfigs = GetSupportedBuildConfigs(XcodeProjectFileGenerator.XcodePlatforms, configurations);
			// if we can't find any configs, we will fail to create a project
			if (AllConfigs.Count == 0)
			{
				return false;
			}

			// verify all configs share the same TargetRules
			if (!AllConfigs.All(x => x.ProjectTarget!.TargetRules == AllConfigs[0].ProjectTarget!.TargetRules))
			{
				throw new BuildException("All Configs must share a TargetRules. This indicates MakeProjectPerTarget is returning false");
			}

			_targetRules = AllConfigs[0].ProjectTarget!.TargetRules;

			// this project makes an app bundle (.app directory instead of a raw executable or dylib) if none of the fings make a non-appbundle
			_isAppBundle = !AllConfigs.Any(x => x.ProjectTarget!.TargetRules!.bIsBuildingConsoleApplication || x.ProjectTarget.TargetRules.bShouldCompileAsDLL);

			// read config settings
			if (AllConfigs.Any(x => x.SupportsIOS))
			{
				IOSPlatform iosPlatform = ((IOSPlatform)UEBuildPlatform.GetBuildPlatform(UnrealTargetPlatform.IOS));
				IOSProjectSettings = iosPlatform.ReadProjectSettings(UProjectFileLocation);
			}

			if (AllConfigs.Any(x => x.SupportsTVOS))
			{
				TVOSPlatform tvosPlatform = ((TVOSPlatform)UEBuildPlatform.GetBuildPlatform(UnrealTargetPlatform.TVOS));
				TVOSProjectSettings = tvosPlatform.ReadProjectSettings(UProjectFileLocation);
			}

			if (AllConfigs.Any(x => x.SupportsVisionOS))
			{
				// this may not exist since it's a PlatformExtension and the VisionOS files may not be preset
				UEBuildPlatform? buildPlatform;
				if (UEBuildPlatform.TryGetBuildPlatform(UnrealTargetPlatform.VisionOS, out buildPlatform))
				{
					IOSPlatform visionOSPlatform = (IOSPlatform)buildPlatform;
					VisionOSProjectSettings = visionOSPlatform.ReadProjectSettings(UProjectFileLocation);
				}
			}

			return true;
		}

		private void InitializeMetadata()
		{

			// read setings from the configs, now that we have a project
			ConfigHierarchy sharedPlatformIni = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, ConfigDirectory, UnrealTargetPlatform.Mac);
			sharedPlatformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "bUseAutomaticCodeSigning", out UseAutomaticSigning);

			Metadata = new Metadata(ProductDirectory, XcodeProjectFileLocation, sharedPlatformIni, SupportsMac, SupportsIOS || SupportsTVOS || SupportsVisionOS);
		}

		public string? FindFile(List<string> paths, UnrealTargetPlatform platform, bool makeRelative)
		{
			foreach (string entry in paths)
			{
				string finalPath = entry.Replace("$(Engine)", Unreal.EngineDirectory.FullName, StringComparison.Ordinal);
				finalPath = finalPath.Replace("$(Project)", ProductDirectory.FullName, StringComparison.Ordinal);
				finalPath = finalPath.Replace("$(Platform)", platform.ToString(), StringComparison.Ordinal);

				//				Console.WriteLine($"Looking for {FinalPath}");
				if (File.Exists(finalPath) || Directory.Exists(finalPath))
				{
					//					Console.WriteLine($"  Found it!");
					if (makeRelative)
					{
						finalPath = new FileReference(finalPath).MakeRelativeTo(XcodeProjectFileLocation.ParentDirectory!);
					}
					return finalPath;
				}
			}
			return null;
		}

		public string ProjectOrEnginePath(string subPath, bool makeRelative, string? altProjectSubPath = null)
		{
			string? finalPath = null;
			if (ProductDirectory != Unreal.EngineDirectory)
			{
				string pathToCheck = Path.Combine(ProductDirectory.FullName, subPath);
				if (File.Exists(pathToCheck) || Directory.Exists(pathToCheck))
				{
					finalPath = pathToCheck;
				}
				else if (altProjectSubPath != null)
				{
					// allow for an alternate project sub path, for back compat. We wouldn't use the the alt path in Engine
					// because we would have fixed it up
					pathToCheck = Path.Combine(ProductDirectory.FullName, altProjectSubPath);
					if (File.Exists(pathToCheck) || Directory.Exists(pathToCheck))
					{
						finalPath = pathToCheck;
					}
				}
			}

			// if the SubPath (or optional AlProjectsubPath) wasn't found, then fall back to engine location
			finalPath ??= Path.Combine(Unreal.EngineDirectory.FullName, subPath);
			if (makeRelative)
			{
				finalPath = new FileReference(finalPath).MakeRelativeTo(XcodeProjectFileLocation.ParentDirectory!);
			}

			return finalPath;
		}

		public void AddModuleForIntelliSense(UEBuildModuleCPP module, CppCompileEnvironment compileEnvironment)
		{
			// one batched files per module per platform
			if (!BatchedFiles.TryGetValue(module.Rules.Target.Platform, out List<UnrealBatchedFiles>? value))
			{
				value = [];
				BatchedFiles[module.Rules.Target.Platform] = value;
			}
			UnrealBatchedFiles fileBatch = new(this, value.Count + 1, module);
			value.Add(fileBatch);
			_moduleToBatch[module] = fileBatch;

			if (compileEnvironment.ForceIncludeFiles.Count == 0)
			{
				// if there are no ForceInclude files, then that means it's a module that forces the includes to come from a generated PCH file
				// and so we will use this for definitions and uniqueness
				if (compileEnvironment.PrecompiledHeaderIncludeFilename != null)
				{
					fileBatch.PCHFile = FileReference.Combine(XcodeProjectFileLocation.ParentDirectory!, "PCHFiles", compileEnvironment.PrecompiledHeaderIncludeFilename.GetFileName());
					DirectoryReference.CreateDirectory(fileBatch.PCHFile.Directory);
					FileReference.Copy(compileEnvironment.PrecompiledHeaderIncludeFilename, fileBatch.PCHFile, true);
				}
			}
			else
			{
				fileBatch.ForceIncludeFiles = compileEnvironment.ForceIncludeFiles.Select(x => x.FullName);
			}

			fileBatch.EnableRTTI = compileEnvironment.UseRTTI;
			fileBatch.SystemIncludePaths.UnionWith(compileEnvironment.SystemIncludePaths);
			fileBatch.UserIncludePaths.UnionWith(compileEnvironment.UserIncludePaths);
		}

		/// <summary>
		/// Adds the toolchain defines of a module to the batch of the module
		/// </summary>
		/// <param name="module">The module, which has no batch unless AddModuleForIntelliSense added it before</param>
		/// <param name="toolchainDefines">The toolchain defines of the module</param>
		public void AddToolchainDefinesForIntelliSense(UEBuildModuleCPP module, ToolchainDefines toolchainDefines)
		{
			if (_moduleToBatch.TryGetValue(module, out UnrealBatchedFiles? fileBatch))
			{
				fileBatch.AllDefines.UnionWith(toolchainDefines.Definitions);
				fileBatch.AllUndefines.UnionWith(toolchainDefines.Undefinitions);
			}
		}

		private List<UnrealBuildConfig> GetSupportedBuildConfigs(List<UnrealTargetPlatform> platforms, List<UnrealTargetConfiguration> configurations)
		{
			List<UnrealBuildConfig> buildConfigs = [];

			//string ProjectName = ProjectFilePath.GetFileNameWithoutExtension();

			ProjectTargetMatrixPolicy policy = ProjectTargetMatrixPolicy.Xcode;
			foreach (UnrealTargetConfiguration configuration in configurations.Where(policy.IsValidConfiguration))
			{
				foreach (UnrealTargetPlatform platform in platforms.Where(policy.IsValidPlatform)) // @todo support other platforms
				{
					// Check we have targets (Expected to be no Engine targets when generating for a single .uproject)
					if (_projectFile!.ProjectTargets.Count == 0 && _projectFile!.BaseDir != Unreal.EngineDirectory)
					{
						throw new BuildException($"Expecting at least one ProjectTarget to be associated with project '{XcodeProjectFileLocation}' in the TargetProjects list ");
					}

					// Now go through all of the target types for this project
					foreach (ProjectTarget projectTarget in _projectFile.ProjectTargets.OfType<ProjectTarget>().Where(projectTarget => policy.IsValidTarget(configuration, platform, projectTarget)))
					{
						CombinationFacts facts = CombinationFacts.Create(new ProjectTargetMatrixEntry(configuration, platform, projectTarget));

						string configName = configuration.ToString();
						if (!MakeProjectPerTarget)
						{
							if (projectTarget.TargetRules!.Type != TargetType.Game && projectTarget.TargetRules.Type != TargetType.Program)
							{
								configName += " " + projectTarget.TargetRules.Type.ToString();
							}
						}

						if (buildConfigs.Where(config => config.DisplayName == configName).ToList().Count == 0)
						{
							string targetName = projectTarget.TargetFilePath.GetFileNameWithoutAnyExtensions();
							(DirectoryReference rootDirectory, string exeName, _) = facts.GetExecutable(ExecutablePathPolicy.Xcode);

							buildConfigs.Add(new UnrealBuildConfig(configName, targetName, exeName, projectTarget, configuration, rootDirectory));
						}
					}
				}
			}

			return buildConfigs;
		}
	}

	abstract class XcodeProjectNode
	{
		// keeps a list of other node this node references, which is used when writing out the whole xcode project file
		public List<XcodeProjectNode> References = [];

		// optional Xcconfig file 
		public XcconfigFile? Xcconfig = null;

		/// <summary>
		/// Abstract function the individual node classes must override to write out the node to the project file
		/// </summary>
		/// <param name="content"></param>
		public abstract void Write(StringBuilder content);

		/// <summary>
		/// Walks the references of the given node to find all nodes of the given type. 
		/// </summary>
		/// <typeparam name="T">Parent class of the nodes to return</typeparam>
		/// <param name="node">Root node to start with</param>
		/// <returns>Set of matching nodes</returns>
		public static IEnumerable<T> GetNodesOfType<T>(XcodeProjectNode node) where T : XcodeProjectNode
		{
			// gather the nodes without recursion
			LinkedList<XcodeProjectNode> nodes = new();
			nodes.AddLast(node);

			// pull off the front of the "deque" amd add its references to the back, gather
			List<XcodeProjectNode> result = [];
			while (nodes.Count > 0)
			{
				XcodeProjectNode head = nodes.First();
				nodes.RemoveFirst();
				head.References.ForEach(x => nodes.AddLast(x));

				// remember them all 
				result.AddRange(head.References);
			}

			// filter down
			return result.OfType<T>();
		}

		public void CreateXcconfigFile(XcodeProject project, UnrealTargetPlatform? platform, string name)
		{
			DirectoryReference xcodeProjectDirectory = project.UnrealData.XcodeProjectFileLocation.ParentDirectory!;
			Xcconfig = new XcconfigFile(xcodeProjectDirectory, platform, name);
			project.FileCollection.AddFileReference(Xcconfig.Guid, Xcconfig.FileRef.MakeRelativeTo(xcodeProjectDirectory), "explicitFileType", "test.xcconfig", "\"<group>\"", "Xcconfigs");
		}

		public virtual void WriteXcconfigFile(ILogger logger)
		{

		}

		/// <summary>
		/// THhis will walk the node reference tree and call WRite on each node to add all needed nodes to the xcode poject file
		/// </summary>
		/// <param name="content"></param>
		/// <param name="node"></param>
		/// <param name="logger"></param>
		/// <param name="writtenNodes"></param>
		public static void WriteNodeAndReferences(StringBuilder content, XcodeProjectNode node, ILogger logger, HashSet<XcodeProjectNode>? writtenNodes = null)
		{
			writtenNodes ??= [];

			// write the node into the xcode project file
			node.Write(content);
			node.WriteXcconfigFile(logger);

			foreach (XcodeProjectNode reference in node.References)
			{
				if (writtenNodes.Add(reference))
				{
					WriteNodeAndReferences(content, reference, logger, writtenNodes);
				}
			}
		}
	}

	class XcodeDependency : XcodeProjectNode
	{
		public XcodeTarget Target;
		public string Guid = XcodeProjectFileGenerator.MakeXcodeGuid();
		public string ProxyGuid = XcodeProjectFileGenerator.MakeXcodeGuid();
		public string ProjectGuid;

		public XcodeDependency(XcodeTarget target, string projectGuid)
		{
			Target = target;
			ProjectGuid = projectGuid;

			References.Add(target);
		}

		public override void Write(StringBuilder content)
		{
			content.WriteLine("/* Begin PBXContainerItemProxy section */");
			content.WriteLine($"\t\t{ProxyGuid} /* PBXContainerItemProxy */ = {{");
			content.WriteLine("\t\t\tisa = PBXContainerItemProxy;");
			content.WriteLine($"\t\t\tcontainerPortal = {ProjectGuid} /* Project object */;");
			content.WriteLine("\t\t\tproxyType = 1;");
			content.WriteLine($"\t\t\tremoteGlobalIDString = {Target.Guid};");
			content.WriteLine($"\t\t\tremoteInfo = \"{Target.Name}\";");
			content.WriteLine("\t\t};");
			content.WriteLine("/* End PBXContainerItemProxy section */");
			content.WriteLine("");

			content.WriteLine("/* Begin PBXTargetDependency section */");
			content.WriteLine($"\t\t{Guid} /* PBXTargetDependency */ = {{");
			content.WriteLine("\t\t\tisa = PBXTargetDependency;");
			content.WriteLine($"\t\t\ttarget = {Target.Guid} /* {Target.Name} */;");
			content.WriteLine($"\t\t\ttargetProxy = {ProxyGuid} /* PBXContainerItemProxy */;");
			content.WriteLine("\t\t};");
			content.WriteLine("/* End PBXTargetDependency section */");
		}
	}

	abstract class XcodeBuildPhase : XcodeProjectNode
	{
		public string Name;
		public string IsAType;
		public string Guid = XcodeProjectFileGenerator.MakeXcodeGuid();
		protected List<XcodeSourceFile> FileItems = [];
		protected List<string> MiscItems = [];

		public XcodeBuildPhase(string name, string isAType)
		{
			Name = name;
			IsAType = isAType;
		}

		public override void Write(StringBuilder content)
		{
			content.WriteLine($"/* Begin {IsAType} section */");
			content.WriteLine(2, $"{Guid} = {{");
			content.WriteLine(3, $"isa = {IsAType};");
			content.WriteLine(3, "buildActionMask = 2147483647;");
			content.WriteLine(3, "files = (");
			foreach (XcodeSourceFile file in FileItems)
			{
				content.WriteLine(4, $"{file.FileGuid} /* {file.Reference.GetFileName()} in {Name} */,");
			}
			content.WriteLine(3, ");");

			foreach (string line in MiscItems)
			{
				content.WriteLine(3, line);
			}

			content.WriteLine(2, "};");
			content.WriteLine($"/* End {IsAType} section */");
		}
	}

	class XcodeSourcesBuildPhase : XcodeBuildPhase
	{
		public XcodeSourcesBuildPhase()
			: base("Sources", "PBXSourcesBuildPhase")
		{
		}

		public void AddFile(XcodeSourceFile file)
		{
			FileItems.Add(file);
		}
	}

	class XcodeResourcesBuildPhase : XcodeBuildPhase
	{
		private readonly XcodeFileCollection _fileCollection;

		public XcodeResourcesBuildPhase(XcodeFileCollection fileCollection)
			: base("Resources", "PBXResourcesBuildPhase")
		{
			_fileCollection = fileCollection;
		}

		public void AddResource(FileReference resource)
		{
			XcodeSourceFile resourceSource = new(resource, null);
			_fileCollection.ProcessFile(resourceSource, true, false, "Resources");

			FileItems.Add(resourceSource);
		}

		public void AddFolderResource(DirectoryReference resource, string groupName)
		{
			XcodeSourceFile resourceSource = new(new FileReference(resource.FullName), null);
			_fileCollection.ProcessFile(resourceSource, true, false, groupName);

			//Project.FileCollection.AddFolderReference(CookedData.MakeRelativeTo(UnrealData.XcodeProjectFileLocation.ParentDirectory!), "CookedData_Game");
			FileItems.Add(resourceSource);
		}
	}

	class XcodeFrameworkBuildPhase : XcodeBuildPhase
	{
		private readonly XcodeFileCollection _fileCollection;

		public XcodeFrameworkBuildPhase(XcodeFileCollection fileCollection)
			: base("Frameworks", "PBXFrameworksBuildPhase")
		{
			_fileCollection = fileCollection;
		}

		public void AddFramework(DirectoryReference framework, string fileRefGuid)
		{
			// Sanitize.None because the directory is already resolved. Resolving it again rebases a build setting in the path
			// onto the working directory.
			XcodeSourceFile frameworkSource = new(new FileReference(framework.FullName, FileReference.Sanitize.None), null, fileRefGuid);
			_fileCollection.ProcessFile(frameworkSource, true, false, "Frameworks", "");
			;
			FileItems.Add(frameworkSource);
		}
	}

	class XcodeCopyFilesBuildPhase : XcodeBuildPhase
	{
		private readonly XcodeFileCollection _fileCollection;

		public XcodeCopyFilesBuildPhase(XcodeFileCollection fileCollection)
			: base("Embed Frameworks", "PBXCopyFilesBuildPhase")
		{
			_fileCollection = fileCollection;

			MiscItems.Add($"dstPath = \"\";");
			MiscItems.Add($"dstSubfolderSpec = 10;");
			MiscItems.Add($"name = \"{Name}\";");
		}

		public void AddFramework(DirectoryReference framework, string fileRefGuid)
		{
			// see XcodeFrameworkBuildPhase.AddFramework for why this isn't sanitized
			XcodeSourceFile frameworkSource = new(new FileReference(framework.FullName, FileReference.Sanitize.None), null, fileRefGuid);
			_fileCollection.ProcessFile(frameworkSource, true, false, "", "settings = {ATTRIBUTES = (CodeSignOnCopy, RemoveHeadersOnCopy, ); };");
			FileItems.Add(frameworkSource);
		}
	}

	class XcodeCopyAppExtFilesBuildPhase : XcodeBuildPhase
	{
		private readonly XcodeFileCollection _fileCollection;
		private readonly ExtensionConfig _extConfig;

		public XcodeCopyAppExtFilesBuildPhase(XcodeFileCollection fileCollection, ExtensionConfig extConfig)
			: base("Embed Foundation Extensions", "PBXCopyFilesBuildPhase")
		{
			_fileCollection = fileCollection;
			_extConfig = extConfig ?? new ExtensionConfig();

			string extType = _extConfig.ExtensionType ?? "";
			if (extType == "BackgroundAssets")
			{
				MiscItems.Add($"dstPath = \"${{EXTENSIONS_FOLDER_PATH}}\";");
				MiscItems.Add($"dstSubfolderSpec = 16;");
			}
			else
			{
				MiscItems.Add($"dstPath = \"\";");
				MiscItems.Add($"dstSubfolderSpec = 13;");
			}

			MiscItems.Add($"name = \"{Name}\";");
		}

		public void AddExtension(DirectoryReference extension, string fileRefGuid)
		{
			XcodeSourceFile extensionSource = new(new FileReference(extension.FullName), null, fileRefGuid);
			_fileCollection.ProcessFile(extensionSource, true, true, "", "settings = {ATTRIBUTES = (RemoveHeadersOnCopy, ); };");
			FileItems.Add(extensionSource);
		}
	}

	class XcodeShellScriptBuildPhase : XcodeBuildPhase
	{
		public XcodeShellScriptBuildPhase(string name, IEnumerable<string> scriptLines, IEnumerable<string> inputs, IEnumerable<string> outputs, bool installOnly = false)
			: base(name, "PBXShellScriptBuildPhase")
		{
			MiscItems.Add($"name = \"{name}\";");

			MiscItems.Add($"inputPaths = (");
			foreach (string input in inputs)
			{
				MiscItems.Add($"\t\"{input}\"");
			}
			MiscItems.Add($");");

			MiscItems.Add($"outputPaths = (");
			foreach (string output in outputs)
			{
				MiscItems.Add($"\t\"{output}\"");
			}
			MiscItems.Add($");");

			//			string Script = String.Join("&#10", ScriptLines);
			string script = String.Join("\\n", scriptLines);
			MiscItems.Add($"shellPath = /bin/sh;");
			MiscItems.Add($"shellScript = \"{script}\";");
			if (installOnly)
			{
				MiscItems.Add("runOnlyForDeploymentPostprocessing = 1;");
			}
		}
	}

	class XcodeBuildConfig : XcodeProjectNode
	{
		public string Guid = XcodeProjectFileGenerator.MakeXcodeGuid();
		public UnrealBuildConfig Info;
		// Because we don't make project-wide .xcconfig files, we need to specify at the project level that all of the platforms are supported,
		// so that the _Build targets will have any platform as a supported platform, otherwise it can only compile for Mac (default Xcode platform)
		private readonly bool _includeAllPlatforms;

		public XcodeBuildConfig(UnrealBuildConfig info, bool includeAllPlatforms)
		{
			Info = info;
			_includeAllPlatforms = includeAllPlatforms;
		}

		public override void Write(StringBuilder content)
		{
			content.WriteLine(2, $"{Guid} /* {Info.DisplayName} */ = {{");
			content.WriteLine(3, "isa = XCBuildConfiguration;");
			if (Xcconfig != null)
			{
				content.WriteLine(3, $"baseConfigurationReference = {Xcconfig.Guid} /* {Xcconfig.Name}.xcconfig */;");
			}
			content.WriteLine(3, "buildSettings = {");
			content.WriteLine(4, "SWIFT_VERSION = 5.0;");
			if (_includeAllPlatforms)
			{
				content.WriteLine(4, $"SUPPORTED_PLATFORMS = \"macosx iphoneos appletvos xros xrsimulator\";");
				content.WriteLine(4, $"ONLY_ACTIVE_ARCH = YES;");

				if (Info.SupportsMac)
				{
					string supportedMacArchitectures = String.Join(" ", XcodeUtils.GetSupportedMacArchitectures(Info.BuildTarget, Info.ProjectTarget?.UnrealProjectFilePath).Architectures.Select(x => x.AppleName));
					content.WriteLine(4, $"\"VALID_ARCHS[sdk=macos*]\" = \"{supportedMacArchitectures}\";");
				}
			}

			content.WriteLine(3, "};");
			content.WriteLine(3, $"name = \"{Info.DisplayName}\";");
			content.WriteLine(2, "};");
		}
	}

	class XcodeBuildConfigList : XcodeProjectNode
	{
		public string Guid = XcodeProjectFileGenerator.MakeXcodeGuid();
		public string TargetName;
		private readonly UnrealData _unrealData;

		public List<XcodeBuildConfig> BuildConfigs = [];

		public bool SupportsMac => Supports(UnrealTargetPlatform.Mac);
		public bool SupportsIOS => Supports(UnrealTargetPlatform.IOS);
		public bool SupportsTVOS => Supports(UnrealTargetPlatform.TVOS);
		public bool SupportsVisionOS => Supports(UnrealTargetPlatform.VisionOS);
		public bool Supports(UnrealTargetPlatform? platform)
		{
			return Platform == platform || (Platform == null && BuildConfigs.Any(x => x.Info.Supports(platform)));
		}

		public UnrealTargetPlatform? Platform;
		public XcodeBuildConfigList(UnrealTargetPlatform? platform, string targetName, UnrealData unrealData, bool includeAllPlatformsInConfig)
		{
			Platform = platform;
			_unrealData = unrealData;

			if (unrealData.AllConfigs.Count == 0)
			{
				throw new BuildException("Created a XcodeBuildConfigList with no BuildConfigs. This likely means a target was created too early");
			}

			TargetName = targetName;

			// create build config objects for each info passed in, and them as references
			IEnumerable<XcodeBuildConfig> configs = unrealData.AllConfigs.Select(x => new XcodeBuildConfig(x, includeAllPlatformsInConfig));
			// filter out configs that dont match a platform if we are single-platform mode
			configs = configs.Where(x => platform == null || x.Info.Supports((UnrealTargetPlatform)platform));
			BuildConfigs = [.. configs];
			References.AddRange(BuildConfigs);
		}

		public override void Write(StringBuilder content)
		{
			// figure out the default configuration to use
			string defaultValue = "Development";
			if (!_unrealData.MakeProjectPerTarget && BuildConfigs.Any(x => x.Info.DisplayName.Contains(" Editor", StringComparison.Ordinal)))
			{
				defaultValue = "Development Editor";
			}

			content.WriteLine(2, $"{Guid} /* Build configuration list for target {TargetName} */ = {{");
			content.WriteLine(3, "isa = XCConfigurationList;");
			content.WriteLine(3, "buildConfigurations = (");
			foreach (XcodeBuildConfig config in BuildConfigs)
			{
				content.WriteLine(4, $"{config.Guid} /* {config.Info.DisplayName} */,");
			}
			content.WriteLine(3, ");");
			content.WriteLine(3, "defaultConfigurationIsVisible = 0;");
			content.WriteLine(3, $"defaultConfigurationName = \"{defaultValue}\";");
			content.WriteLine(2, "};");
		}
	}

	class XcodeTarget : XcodeProjectNode
	{
		public enum Type
		{
			Run_App,
			App_Ext,
			Run_Tool,
			Build,
			Index,
		}

		// Guid for this target
		public string Guid = XcodeProjectFileGenerator.MakeXcodeGuid();
		//		string TargetAppGuid = XcodeProjectFileGenerator.MakeXcodeGuid();

		// com.apple.product-type.application, etc
		readonly string _productType;

		// xcode target type name
		readonly string _targetTypeName;
		readonly Type _targetType;

		// UnrealEngine_Build, etc
		public string Name;

		// QAGame, QAGameEditor, etc
		protected string UnrealTargetName;

		// list of build configs this target supports (for instance, the Index target only indexes a Development config) 
		public XcodeBuildConfigList? BuildConfigList;

		// dependencies for this target
		public List<XcodeDependency> Dependencies = [];

		// build phases for this target (source, resource copying, etc)
		public List<XcodeBuildPhase> BuildPhases = [];

		private readonly FileReference? _gameProject;

		public XcodeTarget(Type type, UnrealData unrealData, string? overrideName = null)
		{
			// when we are content only, we do not want to build with the uproject on the commandline, we will be building UnrealGame 
			_gameProject = unrealData.IsContentOnlyProject ? null : unrealData.UProjectFileLocation;

			string configName;
			_targetType = type;
			switch (type)
			{
				case Type.Run_App:
					_productType = "com.apple.product-type.application";
					_targetTypeName = "PBXNativeTarget";
					configName = "_Run";
					break;
				case Type.App_Ext:
					_productType = "com.apple.product-type.app-extension";
					_targetTypeName = "PBXNativeTarget";
					configName = "_Run";
					break;
				case Type.Run_Tool:
					_productType = "com.apple.product-type.tool";
					_targetTypeName = "PBXNativeTarget";
					configName = "_Run";
					break;
				case Type.Build:
					_productType = "com.apple.product-type.library.static";
					_targetTypeName = "PBXLegacyTarget";
					configName = "_Build";
					break;
				case Type.Index:
					_productType = "com.apple.product-type.library.static";
					_targetTypeName = "PBXNativeTarget";
					configName = "_Index";
					break;
				default:
					throw new BuildException($"Unhandled target type {type}");
			}

			// set up names. This is passed to UBT, which resolves targets by their .Target.cs file base name, so it has to be
			// the original name - TargetRules.Name can be overridden to another target's name and would then build that one.
			UnrealTargetName = unrealData.TargetRules.OriginalName;
			Name = overrideName ?? (unrealData.XcodeProjectName + configName);
		}

		public void AddDependency(XcodeTarget target, XcodeProject project)
		{
			XcodeDependency dependency = new(target, project.Guid);
			Dependencies.Add(dependency);
			References.Add(dependency);
		}

		public override void Write(StringBuilder content)
		{
			content.WriteLine($"/* Begin PBXNativeTarget section ({_targetType}) */");

			content.WriteLine(2, $"{Guid} /* {Name} */ = {{");
			content.WriteLine(3, $"isa = {_targetTypeName};");

			content.WriteLine(3, $"buildConfigurationList = {BuildConfigList!.Guid} /* Build configuration list for {_targetTypeName} \"{Name}\" */;");

			if (_targetType == Type.Build)
			{
				// get paths to Unreal bits to be able to run UBT
				string uprojectParam = _gameProject == null ? "" : $"{_gameProject.FullName.Replace(" ", "\\ ", StringComparison.Ordinal)}";
				string ueDir = XcodeFileCollection.ConvertPath(Path.GetFullPath(Directory.GetCurrentDirectory() + "../../.."));
				string buildToolPath = ueDir + "/Engine/Build/BatchFiles/Mac/XcodeBuild.sh";

				// insert elements to call UBT when building
				content.WriteLine(3, $"buildArgumentsString = \"$(ACTION) {UnrealTargetName} $(PLATFORM_NAME) $(CONFIGURATION) \\\"{uprojectParam}\\\"\";");
				content.WriteLine(3, $"buildToolPath = \"{buildToolPath}\";");
				content.WriteLine(3, $"buildWorkingDirectory = \"{ueDir}\";");
			}
			content.WriteLine(3, "buildPhases = (");
			foreach (XcodeBuildPhase buildPhase in BuildPhases)
			{
				content.WriteLine(4, $"{buildPhase.Guid} /* {buildPhase.Name} */,");
			}
			content.WriteLine(3, ");");
			content.WriteLine(3, "dependencies = (");
			foreach (XcodeDependency dependency in Dependencies)
			{
				content.WriteLine(4, $"{dependency.Guid} /* {dependency.Target.Name} */,");
			}
			content.WriteLine(3, ");");
			content.WriteLine(3, $"name = \"{Name}\";");
			content.WriteLine(3, "passBuildSettingsInEnvironment = 1;");
			content.WriteLine(3, $"productType = \"{_productType}\";");
			WriteExtraTargetProperties(content);
			content.WriteLine(2, "};");

			content.WriteLine($"/* End PBXNativeTarget section ({_targetType})*/");
		}

		/// <summary>
		/// Let subclasses add extra properties into this target section
		/// </summary>
		protected virtual void WriteExtraTargetProperties(StringBuilder content)
		{
			// nothing by default
		}
		
		private static readonly Dictionary<string, string> s_plistFileMap = new(StringComparer.OrdinalIgnoreCase);
		protected static string GetPlistSigningName(string provisionSetting, UnrealData unrealData, ILogger logger)
		{
			string? signingName;
			lock (s_plistFileMap)
			{
				if (!s_plistFileMap.TryGetValue(provisionSetting, out signingName))
				{
					FileReference profileFile = AppleExports.ConvertFilePath(unrealData.UProjectFileLocation?.Directory, provisionSetting);

					// get mobile provision UUID, either directly or from the provision
					if (profileFile.GetExtension() == ".mobileprovision")
					{
						// extract UUID from .mobileprovision
						string command = $"-c \"egrep -a -A 2 UUID {profileFile.FullName.Replace(" ", "\\ ", StringComparison.Ordinal)} | grep string | xargs\"";
						string uuid = Utils.RunLocalProcessAndReturnStdOut("/bin/sh", command);
						// extract from <string>XXX-XXX-XXX</string>
						uuid = uuid.Substring("<string>".Length, uuid.Length - "<string></string>".Length);

						// make sure it's living in user's library
						// (note: i couldn't find a way to install it without opening Xcode, so copying it works well enough)
						FileReference installedProfileFile = FileReference.Combine(AppleExports.GetProvisionDirectory(), $"{uuid}.mobileprovision");

						// copy if needed
						if (!FileReference.Exists(installedProfileFile))
						{
							DirectoryReference.CreateDirectory(installedProfileFile.Directory);
							FileReference.Copy(profileFile, installedProfileFile);
							logger.LogInformation("Copying project's provision '{SourceProvision}' to your library: '{TargetProvision}'", profileFile, installedProfileFile);
						}

						signingName = uuid;
					}
					else
					{
						signingName = provisionSetting;
					}

					s_plistFileMap[provisionSetting] = signingName;
				}
			}

			return signingName!;
		}
	}

	#region Read-only accessor properties
#pragma warning disable CS1591
	public class ExtensionConfig
	{
		public int FileVersion { get; set; }
		public string? ExtensionType { get; set; }
		public string? Description { get; set; }
		public string? LocalizationsPath { get; set; }
		public string[] Products { get; set; } = [];
		public string[] Frameworks { get; set; } = [];
	}
#pragma warning restore CS1591
	#endregion
	
	class XcodeRunTarget : XcodeTarget
	{
		private readonly string _productGuid = XcodeProjectFileGenerator.MakeXcodeGuid();
		private readonly UnrealData _unrealData;
		public readonly UnrealTargetPlatform Platform;
		public readonly TargetType TargetType;

		// For frameworks whose directory depends on the build configuration, the embed path holds that directory as
		// $(UE_EMBED_FRAMEWORK_DIR_<Name>), and this holds the variable's value per config.
		// Written by ProcessFrameworks, read by WriteXcconfigFile.
		private readonly Dictionary<string, IReadOnlyDictionary<UnrealTargetConfiguration, DirectoryReference>> _perConfigFrameworkDirs = [];

		private static readonly JsonSerializerOptions s_extensionConfigSerializerOptions = new() { PropertyNameCaseInsensitive = true };

		public XcodeRunTarget(XcodeProject project, string targetName, TargetType targetType, UnrealTargetPlatform platform, XcodeBuildTarget? buildTarget, XcodeProjectFile projectFile, ILogger logger)
			: base(project.UnrealData.IsAppBundle(platform) ? XcodeTarget.Type.Run_App : XcodeTarget.Type.Run_Tool, project.UnrealData,
				  targetName + (XcodeProjectFileGenerator.PerPlatformMode == XcodePerPlatformMode.OneWorkspacePerPlatform ? "" : $"_{platform}"))
		{
			TargetType = targetType;
			Platform = platform;
			_unrealData = project.UnrealData;

			BuildConfigList = new XcodeBuildConfigList(platform, Name, project.UnrealData, includeAllPlatformsInConfig: false);
			References.Add(BuildConfigList);

			// add the Product item to the project to be visible in left pane
			project.FileCollection.AddFileReference(_productGuid, _unrealData.ProductName, "explicitFileType", project.UnrealData.IsAppBundle(platform) ? "wrapper.application" : "\"compiled.mach-o.executable\"", "BUILT_PRODUCTS_DIR", "Products");

			if (project.UnrealData.IsAppBundle(platform))
			{
				XcodeResourcesBuildPhase resourcesBuildPhase = new(project.FileCollection);
				BuildPhases.Add(resourcesBuildPhase);
				References.Add(resourcesBuildPhase);

				ProcessFrameworks(resourcesBuildPhase, project, projectFile, logger);
				ProcessScripts(project, projectFile);
				ProcessAssets(resourcesBuildPhase);
			}

			if (buildTarget != null)
			{
				AddDependency(buildTarget, project);
			}

			// Check if there's any app extensions for iOS 
			if (platform == UnrealTargetPlatform.IOS)
			{
				if (project.UnrealData.UProjectFileLocation != null)
				{
					DirectoryReference projectDirectory = project.UnrealData.ProductDirectory;
					string projectExtensionsDir = Path.Combine(projectDirectory.FullName, "Build", "IOS", "Extensions");
					if (Directory.Exists(projectExtensionsDir))
					{
						foreach (DirectoryInfo di in new System.IO.DirectoryInfo(projectExtensionsDir).EnumerateDirectories().OrderBy(x => x.Name, StringComparer.Ordinal))
						{
							// Get the .uappex details file for this extension
							ExtensionConfig? extConfig;
							string uappexPath = Path.Combine(di.FullName, di.Name) + ".uappex";
							if (File.Exists(uappexPath))
							{
								string jsonText = File.ReadAllText(uappexPath);
								extConfig = JsonSerializer.Deserialize<ExtensionConfig>(jsonText, s_extensionConfigSerializerOptions);
								if (extConfig == null)
								{
									logger.LogWarning("Error loading extension '{Name}.uappex' file. Skipping Extension...", di.Name);
									continue;
								}
							}
							else
							{
								logger.LogWarning("There is no extension '{Name}.uappex' file. Skipping Extension...", di.Name);
								continue;
							}
							
							// Check that this appex should be added to this Produst instance. ie: there maybe be multiple programs/products
							// defined in the Project, but only a one or more might need this extension
							if (!extConfig.Products.Contains(project.UnrealData.ProductName))
							{
								continue;
							}

							logger.LogInformation("Adding App Extension Target '{Name}' to '{ProductName}'", di.Name, project.UnrealData.ProductName);
							
							// assume each Extension in here will create a resulting Extension.appex
							string extension = di.Name + ".appex";
							string extensionGuid = XcodeProjectFileGenerator.MakeXcodeGuid();
							XcodeCopyAppExtFilesBuildPhase embedAppExt = new(project.FileCollection, extConfig);
							
							// Get the source files
							foreach (FileSystemInfo fsi in di.EnumerateFileSystemInfos().OrderBy(x => x.Name, StringComparer.Ordinal))
							{
								if (fsi.Name.StartsWith('.') || fsi.Name.EndsWith(".uappex", StringComparison.Ordinal))
								{
									continue;
								}

								FileReference fileRef = new(fsi.FullName);
								string fileGuid = XcodeProjectFileGenerator.MakeXcodeGuid();
								XcodeSourceFile sourceFile = new(fileRef, fileRef.Directory, fileGuid);
								project.FileCollection.ProcessFile(sourceFile, true, false, "Source");
								// Logger.LogInformation("  AppEx file:'{FileRef}'  FileRef: '{FileGuid}' GUID:'{ExtensionGuid}'", FileRef, FileGuid, ExtensionGuid);
							}
							
							project.FileCollection.AddFileReference(extensionGuid, extension, "explicitFileType", "wrapper.app-extension", "BUILT_PRODUCTS_DIR", "Products");

							DirectoryReference finalAppExtDir = DirectoryReference.Combine(projectDirectory, di.Name);
							embedAppExt.AddExtension(finalAppExtDir, extensionGuid);
							
							BuildPhases.Add(embedAppExt);
							References.Add(embedAppExt);
							
							// Also need a (Native)Run Target for this extension
							XcodeAppExtRunTarget runTarget = new(project, extConfig, di.Name, extensionGuid, UnrealTargetPlatform.IOS, buildTarget, projectFile, di, logger);
							project.AppExtRunTargets.Add(runTarget);
							project.References.Add(runTarget);
						}
					}
				}
			}

			CreateXcconfigFile(project, platform, $"{Name}");
			// create per-config Xcconfig files
			foreach (XcodeBuildConfig config in BuildConfigList.BuildConfigs)
			{
				config.CreateXcconfigFile(project, platform, $"{Name}_{config.Info.DisplayName.Replace(" ", "", StringComparison.Ordinal)}");
			}
		}

		/// <summary>
		/// Write some scripts to do some fixup with how UBT links files. There is currently a difference between Mac and IOS/TVOS:
		/// All:
		///   - The staged files gets pulled into the .app for a self-contained app, created at Xcode build time, unless an envvar is set
		///       that tells this script to skip the copy. This allows UAT to potentially skip copying staged files before we stage
		///       ("BuildCookRun -build -cook -stage -package" can skip the copying until the -package step).
		///       Also we don't copy anything if this is the engine, no-project, build, and an 
		/// Mac:
		///   - UBT will link executable next to .app
		///   - We will copy it into .app here, similar to iOS
		///   - However, during Archiving, the .app is created in a intermediate location, so then here we copy from Binaries/Mac to the intermediate location
		///     - Trying to have UBT link directly to the intermeidate location causes various issues, so we copy it like IOS does
		/// IOS/TVOS:
		///   - IOS will link to Binaries/IOS/Foo
		///   - During normal operation, here we copy from Binaries/IOS/Foo to Binaries/IOS/Foo.app/Foo
		///     - Note that IOS and Mac have different internal directory structures (which EXECUTABLE_PATH expresses)
		///   - When Archiving, we copy from Binaries/IOS/Foo to the intermediate location's .app
		/// All:
		///   - At this point, the executable is in the correct spot, and so CONFIGURATION_BUILD_DIR/EXECUTABLE_PATH points to it
		///   - So here we gneerate a dSYM from the executable, copying it to where Xcode wants it (DWARF_DSYM_FOLDER_PATH/DWARF_DSYM_FILE_NAME), and
		///       then we strip the executable in place
		/// </summary>
		/// <param name="project"></param>
		/// <param name="projectFile"></param>
		protected void ProcessScripts(XcodeProject project, XcodeProjectFile projectFile)
		{
			// UBT no longer copies the executable into the .app directory in PostBuild, so we do it here
			// EXECUTABLE_NAME is Foo, EXECUTABLE_PATH is Foo.app/Foo
			// NOTE: We read from hardcoded location where UBT writes to, but we write to CONFIGURATION_BUILD_DIR because
			// when Archiving, the .app is somewhere else
			List<string> copyScript =
			[
				"set -eo pipefail",

				"SRC_EXE=\\\"${UE_BINARIES_DIR}/${UE_UBT_BINARY_SUBPATH}\\\"",
				"DEST_EXE=\\\"${CONFIGURATION_BUILD_DIR}/${EXECUTABLE_PATH}\\\"",
				"DEST_EXE_DIR=`dirname \\\"${DEST_EXE}\\\"`",
				"",
				"echo Copying executable and any standalone dylibs into ${DEST_EXE_DIR} but do not overwrite unless src is newer",
				"mkdir -p \\\"${DEST_EXE_DIR}\\\"",
				"rsync -au \\\"${SRC_EXE}\\\" \\\"${DEST_EXE}\\\"",
			];

			if (projectFile.GetNativeTargetInfo(Platform)?.Dylibs is IReadOnlyList<ModuleRules.RuntimeDependency> dylibs)
			{
				foreach (ModuleRules.RuntimeDependency dylib in dylibs)
				{
					// make it absolute if it was relative (to Engine/Source)
					string fixedSource = dylib.SourcePath!;
					if (!fixedSource.StartsWith('/'))
					{
						fixedSource = $"${{UE_ENGINE_DIR}}/Source/{fixedSource}";
					}

					// make it relative to Binaries dir
					string fixedDest = dylib.Path.Replace("$(BinaryOutputDir)", "", StringComparison.Ordinal);
					copyScript.Add($"ditto \\\"{fixedSource}\\\" \\\"${{DEST_EXE_DIR}}{fixedDest}\\\"");
				}
			}

			copyScript.Add("");

			if (project.UnrealData.TargetRules.Type == TargetType.Editor && _unrealData.TargetRules.LinkType == TargetLinkType.Modular)
			{
				// Editor just need the above script to copy executable into .app

				XcodeShellScriptBuildPhase editorCopyScriptPhase = new("Copy Executable into .app", copyScript, [], [$"/dev/null"]);
				BuildPhases.Add(editorCopyScriptPhase);
				References.Add(editorCopyScriptPhase);
				return;
			}
			else
			{
				// rsync the Staged build into the .app, unless the UE_SKIP_STAGEDDATA_SYNC var is set to 1
				// editor builds don't need staged content in them

				bool isEngineBuild = project.UnrealData.UProjectFileLocation == null;
				string defaultStageDir = isEngineBuild ? "" : "${UE_PROJECT_DIR}/Saved/StagedBuilds/${UE_TARGET_PLATFORM_NAME}";
				string syncSourceSubdir = (Platform == UnrealTargetPlatform.Mac) ? "" : "/cookeddata";
				string syncDestSubdir = (Platform == UnrealTargetPlatform.Mac) ? "/UE" : "/cookeddata";
				string executableKey = $"UE_{Platform.ToString().ToUpperInvariant()}_EXECUTABLE_NAME";

				copyScript.AddRange(
				[
					"# Skip syncing if desired",
					"if [[ ${UE_SKIP_STAGEDDATA_SYNC} -eq 1 ]]; then exit 0; fi",
					"",
					"# When building engine projects, like UnrealGame, we don't have data to stage unless something has specified UE_OVERRIDE_STAGE_DIR",
					"if [[ -z ${UE_OVERRIDE_STAGE_DIR} ]]; then ",
					$"STAGED_DIR=\\\"{defaultStageDir}\\\"",
					"else",
					"  STAGED_DIR=\\\"${UE_OVERRIDE_STAGE_DIR}\\\"",
					"fi",
					"if [[ -z ${STAGED_DIR} ]]; then exit 0; fi",
				]);

				// Programs have an optional Staged dir - usually they aren't staged, but allow it to be staged if it was
				if (TargetType != TargetType.Program)
				{
					copyScript.AddRange(
					[
						"# Make sure the staged directory exists and has files in it",
						"if [[ ! -e \\\"${STAGED_DIR}\\\" || ! $(ls -A \\\"${STAGED_DIR}\\\") ]]; then ",
						"  echo =========================================================================================",
						"  echo \\\"WARNING: To run, you must have a valid staged build directory. The Staged location is:\\\"",
						"  echo \\\"  ${STAGED_DIR}\\\"",
						"  echo \\\"Use the editor's Platforms menu, or run a command like::\\\"",
						$"  echo \\\"./RunUAT.sh BuildCookRun -platform={Platform} -project=<project> -build -cook -stage -pak\\\"",
						"  echo =========================================================================================",
						"  exit -0 ",
						"fi",
					]);
				}
				else
				{
					copyScript.AddRange(
					[
						"# Make sure the staged directory exists and has files in it",
						"if [[ ! -e ${STAGED_DIR} ]]; then ",
						"  # Make sure the target doesn't exist (so if we delete the Staged dir, it goes back to unstaged",
						$"  rm -rf \\\"${{CONFIGURATION_BUILD_DIR}}/${{CONTENTS_FOLDER_PATH}}{syncDestSubdir}\\\"",
						"  exit -0",
						"fi",
					]);
					;
				}

				// when we bring stated data into the .app, we have to skip some temp stuff that went into it
				string[] exclusions =
				[
					"-/Info.plist",
					"-/Manifest_*",
					$"-/*.app", // remove the staged .app from the root dir, it's hard to do by name due to ProjectName in staging, and TargetName, etc here
				];

				// make a string like --exclude=/Info.plist --exclude=/Manifest_* ...
				string excludeString = String.Join(" ", exclusions.Select(x => (x[0] == '+' ? "--include" : "--exclude") + $"=\\\"{x.Substring(1)}\\\""));

				// copy uecommandline.txt and UPL build output for IOS type platforms
				if (Platform != UnrealTargetPlatform.Mac)
				{
					copyScript.AddRange(
					[
						"if [[ -e \\\"${STAGED_DIR}/uecommandline.txt\\\" ]]; then",
						"  echo \\\"Syncing ${STAGED_DIR}/uecommandline.txt to ${CONFIGURATION_BUILD_DIR}/${CONTENTS_FOLDER_PATH}\\\"",
						"  cp \\\"${STAGED_DIR}/uecommandline.txt\\\" \\\"${CONFIGURATION_BUILD_DIR}/${CONTENTS_FOLDER_PATH}\\\"",
						"fi",
						"UPL_BUILD_DIR=${UE_PROJECT_DIR}/Intermediate/IOS/UPLBuild/",
						"if [[ -e \\\"${UPL_BUILD_DIR}\\\" ]]; then",
						"  echo \\\"Syncing ${UPL_BUILD_DIR} to ${CONFIGURATION_BUILD_DIR}/${CONTENTS_FOLDER_PATH}\\\"",
						"  rsync -a \\\"${UPL_BUILD_DIR}\\\" \\\"${CONFIGURATION_BUILD_DIR}/${CONTENTS_FOLDER_PATH}\\\"",
						"fi"
					]);
				}

				copyScript.AddRange(
				[
					"",
					$"echo \\\"Syncing ${{STAGED_DIR}}{syncSourceSubdir} to ${{CONFIGURATION_BUILD_DIR}}/${{CONTENTS_FOLDER_PATH}}{syncDestSubdir}\\\"",
					$"if [[ -e  \\\"${{STAGED_DIR}}{syncSourceSubdir}\\\" ]]; then",
					$"rsync -a --delete {excludeString} \\\"${{STAGED_DIR}}{syncSourceSubdir}/\\\" \\\"${{CONFIGURATION_BUILD_DIR}}/${{CONTENTS_FOLDER_PATH}}{syncDestSubdir}\\\"",
					"else",
					"  echo =========================================================================================",
					"  echo \\\"WARNING: To run, you must have a valid staged sync source directory. The Staged SyncSource location is:\\\"",
					$"  echo \\\"${{STAGED_DIR}}{syncSourceSubdir}\\\"",
					"  echo \\\"Use the editor's Platforms menu, or run a command like::\\\"",
					$"  echo \\\"./RunUAT.sh BuildCookRun -platform={Platform} -project=<project> -build -cook -stage -pak\\\"",
					"  echo =========================================================================================",
					"  exit -0 ",
					"fi",
				]);
			}

			// run this script every time, but xcode will show a warning if there isn't _some_ output
			string scriptOutput = $"/dev/null";
			XcodeShellScriptBuildPhase copyScriptPhase = new("Copy Executable and Staged Data into .app", copyScript, [], [scriptOutput]);
			BuildPhases.Add(copyScriptPhase);
			References.Add(copyScriptPhase);

			// always generate a dsym file when we archive, and by having Xcode do it, it will be put into the archive properly
			// (note bInstallOnly which will make this onle run when archiving)
			List<string> dsymScript = [];

			bool usePremadeDSYMInXcArchive;
			// get ini file for the platform
			ConfigHierarchy platformIni = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, _unrealData.ConfigDirectory, Platform);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "bUsePremadeDSYMInXcArchive", out usePremadeDSYMInXcArchive);

			if (usePremadeDSYMInXcArchive)
			{
				dsymScript.AddRange(
				[
					"set -e",
					"",
					"# Copy a dsym from next to the executable",
					"SRC_DSYM=\\\"${UE_BINARIES_DIR}/${UE_UBT_BINARY_SUBPATH}.dSYM\\\"",
					"if [[ -e \\\"${SRC_DSYM}\\\" ]]; then",
					"  echo Using pre-existing dSYM at \\\"${SRC_DSYM}\\\"",
					"  ditto \\\"${SRC_DSYM}\\\" \\\"${DWARF_DSYM_FOLDER_PATH}/${DWARF_DSYM_FILE_NAME}\\\"",
					"fi"
				]);
			}
			else
			{
				dsymScript.AddRange(
				[
					"set -e",
					"",
					"# Run the wrapper dsym generator",
					"\\\"${UE_ENGINE_DIR}/Build/BatchFiles/Mac/GenerateUniversalDSYM.sh\\\" \\\"${CONFIGURATION_BUILD_DIR}/${EXECUTABLE_PATH}\\\" \\\"${DWARF_DSYM_FOLDER_PATH}/${DWARF_DSYM_FILE_NAME}\\\"",
				]);
			}
			string stripCommand = "strip -S -no_code_signature_warning -D \\\"${CONFIGURATION_BUILD_DIR}/${EXECUTABLE_PATH}\\\"";
			if (Platform == UnrealTargetPlatform.IOS || Platform == UnrealTargetPlatform.TVOS)
			{
				// We only strip local/debug symbols. Globals should be preserved even in binaries,
				// as we expose operators new/delete.
				stripCommand = "strip -x -S -no_code_signature_warning -D \\\"${CONFIGURATION_BUILD_DIR}/${EXECUTABLE_PATH}\\\"";
			}
			dsymScript.AddRange(
			[
				stripCommand,
				"",
				"# Remove any unused architectures from dylibs in the .app (param1) that don't match the executable (param2). Also error if a dylib is missing arches",
				"\\\"${UE_ENGINE_DIR}/Build/BatchFiles/Mac/ThinApp.sh\\\" \\\"${CONFIGURATION_BUILD_DIR}/${CONTENTS_FOLDER_PATH}\\\" \\\"${CONFIGURATION_BUILD_DIR}/${EXECUTABLE_PATH}\\\"",
			]);

			string dsymScriptInput = $"\\\"$(CONFIGURATION_BUILD_DIR)/$(EXECUTABLE_PATH)\\\"";
			string dsymScriptOutput = $"\\\"$(DWARF_DSYM_FOLDER_PATH)/$(DWARF_DSYM_FILE_NAME)\\\"";
			XcodeShellScriptBuildPhase dsymScriptPhase = new("Generate dsym for archive, and strip", dsymScript, [dsymScriptInput], [dsymScriptOutput], installOnly: true);
			BuildPhases.Add(dsymScriptPhase);
			References.Add(dsymScriptPhase);
		}
		private void ProcessAssets(XcodeResourcesBuildPhase resourcesBuildPhase)
		{
			List<string> storyboardPaths =
			[
				"$(Project)/Build/$(Platform)/Resources/Interface/LaunchScreen.storyboardc",
				"$(Project)/Build/$(Platform)/Resources/Interface/LaunchScreen.storyboard",
				"$(Project)/Build/Apple/Resources/Interface/LaunchScreen.storyboardc",
				"$(Project)/Build/Apple/Resources/Interface/LaunchScreen.storyboard",
				"$(Engine)/Build/$(Platform)/Resources/Interface/LaunchScreen.storyboardc",
				"$(Engine)/Build/$(Platform)/Resources/Interface/LaunchScreen.storyboard",
				"$(Engine)/Build/Apple/Resources/Interface/LaunchScreen.storyboardc",
				"$(Engine)/Build/Apple/Resources/Interface/LaunchScreen.storyboard",
				"$(Project)/Build/IOS/Resources/Interface/LaunchScreen.storyboard",
				"$(Engine)/Build/IOS/Resources/Interface/LaunchScreen.storyboardc",
			];

			// look for Assets (in normal place, or an alternate for Programs)
			string? storyboardPath;
			string assetsSubPath = $"Build/{Platform}/Resources/Assets.xcassets";
			string assetsAltSubPath = $"Resources/{Platform}/Assets.xcassets";

			//default to IOS path for other platforms (eg VisionOS)
			if (Platform != UnrealTargetPlatform.TVOS &&
			    Platform != UnrealTargetPlatform.IOS &&
			    Platform != UnrealTargetPlatform.Mac)
			{
				assetsSubPath = $"Build/IOS/Resources/Assets.xcassets";
			}
			string assetsPath = _unrealData.ProjectOrEnginePath(assetsSubPath, false, assetsAltSubPath);
			resourcesBuildPhase.AddResource(new FileReference(assetsPath));
			storyboardPath = _unrealData.FindFile(storyboardPaths, Platform, false);

			// Only use the engine icon with the engine catalog, preserving project app icons.
			// AppIcon must match ASSETCATALOG_COMPILER_APPICON_NAME.
			string iconComposerSubPath = $"{assetsSubPath.Substring(0, assetsSubPath.LastIndexOf('/'))}/AppIcon.icon";
			string iconComposerAltSubPath = $"{assetsAltSubPath.Substring(0, assetsAltSubPath.LastIndexOf('/'))}/AppIcon.icon";
			string iconComposerPath = _unrealData.ProjectOrEnginePath(iconComposerSubPath, false, iconComposerAltSubPath);
			bool isEngineIcon = iconComposerPath == Path.Combine(Unreal.EngineDirectory.FullName, iconComposerSubPath);
			bool isEngineCatalog = assetsPath == Path.Combine(Unreal.EngineDirectory.FullName, assetsSubPath);
			if (Directory.Exists(iconComposerPath) && (!isEngineIcon || isEngineCatalog))
			{
				resourcesBuildPhase.AddResource(new FileReference(iconComposerPath));
			}

			if (storyboardPath != null)
			{
				resourcesBuildPhase.AddResource(new FileReference(storyboardPath));
			}

			if (Platform == UnrealTargetPlatform.IOS || Platform == UnrealTargetPlatform.TVOS)
			{
				List<string> launchImagePaths =
				[
					"$(Project)/Build/$(Platform)/Resources/Graphics/LaunchScreenIOS.png",
					"$(Engine)/Build/$(Platform)/Resources/Graphics/LaunchScreenIOS.png",
				];

				string? launchImagePath = _unrealData.FindFile(launchImagePaths, UnrealTargetPlatform.IOS, false);
				if (launchImagePath != null)
				{
					resourcesBuildPhase.AddResource(new FileReference(launchImagePath));
				}
			}

			string? localizationsPlatform = null;
			
			if (Platform == UnrealTargetPlatform.Mac)
			{
				localizationsPlatform = "Mac";
				resourcesBuildPhase.AddFolderResource(DirectoryReference.Combine(Unreal.EngineDirectory, "Build/Mac/Resources/UEMetadata"), "Resources");
				if (_unrealData.Metadata?.ProjectPrivacyInfoFiles.ContainsKey(MetadataPlatform.Mac) == true)
				{
					MetadataItem privacyInfo = _unrealData.Metadata.ProjectPrivacyInfoFiles[MetadataPlatform.Mac];
					if (privacyInfo.XcodeProjectRelative != null)
					{
						resourcesBuildPhase.AddResource(FileReference.Combine(_unrealData.XcodeProjectFileLocation.ParentDirectory!, privacyInfo.XcodeProjectRelative));
					}
				}
			}
			else if (Platform == UnrealTargetPlatform.IOS || Platform == UnrealTargetPlatform.TVOS || Platform == UnrealTargetPlatform.VisionOS)
			{
				localizationsPlatform = "IOS";
				resourcesBuildPhase.AddFolderResource(DirectoryReference.Combine(Unreal.EngineDirectory, "Build/IOS/Resources/UEMetadata"), "Resources");
				if (_unrealData.Metadata?.ProjectPrivacyInfoFiles.ContainsKey(MetadataPlatform.IOS) == true)
				{
					MetadataItem privacyInfo = _unrealData.Metadata.ProjectPrivacyInfoFiles[MetadataPlatform.IOS];
					if (privacyInfo.XcodeProjectRelative != null)
					{
						resourcesBuildPhase.AddResource(FileReference.Combine(_unrealData.XcodeProjectFileLocation.ParentDirectory!, privacyInfo.XcodeProjectRelative));
					}
				}
			}

			if (localizationsPlatform != null)
			{
				DirectoryReference localizationsDir = DirectoryReference.Combine(_unrealData.ProductDirectory, "Build", localizationsPlatform, "Resources", "Localizations");
				if (DirectoryReference.Exists(localizationsDir))
				{
					IEnumerable<DirectoryReference> localizations = DirectoryReference.EnumerateDirectories(localizationsDir, "*.lproj").OrderBy(x => x.FullName, StringComparer.Ordinal);
					foreach (DirectoryReference localization in localizations)
					{
						resourcesBuildPhase.AddFolderResource(localization, "Resources");
					}					
				}
			}

			string? extraFolderToCopyToApp;
			ConfigHierarchy platformIni = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, _unrealData.ConfigDirectory, Platform);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "ExtraFolderToCopyToApp", out extraFolderToCopyToApp);

			if (extraFolderToCopyToApp != null)
			{
				List<string> resourcesToBundlePaths = [extraFolderToCopyToApp];

				string? resourcesToBundlePath = _unrealData.FindFile(resourcesToBundlePaths, Platform, false);
				if (resourcesToBundlePath != null)
				{
					resourcesBuildPhase.AddFolderResource(new DirectoryReference(resourcesToBundlePath), "Resources");
				}
			}
		}
		protected void ProcessFrameworks(XcodeResourcesBuildPhase resourcesBuildPhase, XcodeProject project, XcodeProjectFile projectFile, ILogger logger)
		{
			// look up to see if we had cached any Frameworks
			XcodeNativeTargetInfo? nativeTargetInfo = projectFile.GetNativeTargetInfo(Platform);
			if (nativeTargetInfo?.Bundles is IReadOnlyList<UEBuildBundleResource> bundles)
			{
				foreach (UEBuildBundleResource bundle in bundles)
				{
					resourcesBuildPhase.AddFolderResource(new DirectoryReference(bundle.ResourcePath!), "Resources");
				}
			}

			if (nativeTargetInfo?.Frameworks is IReadOnlyList<UEBuildFramework> frameworks)
			{
				// Build settings can only be named with letters, digits and underscores, so fold anything else in the framework name.
				static string MakeEmbedDirVariableName(string frameworkName)
				{
					StringBuilder builder = new("UE_EMBED_FRAMEWORK_DIR_");
					foreach (char letter in frameworkName)
					{
						bool isAllowed = (letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z') || (letter >= '0' && letter <= '9');
						builder.Append(isAllowed ? letter : '_');
					}
					return builder.ToString();
				}

				// A declared directory comes in the same form as Path, so it may name the .framework bundle or the directory
				// holding it. The embed path appends the bundle name, so reduce either form to the directory holding the bundle.
				static DirectoryReference MakeEmbedDirValue(DirectoryReference dir)
				{
					return dir.HasExtension(".framework") || dir.HasExtension(".xcframework") ? dir.ParentDirectory! : dir;
				}

				XcodeCopyFilesBuildPhase embedFrameworks = new(project.FileCollection);
				XcodeFrameworkBuildPhase frameworkPhase = new(project.FileCollection);

				// filter frameworks that need to installed into the .app (either the framework or a bundle inside a .zip)
				IEnumerable<UEBuildFramework> installedFrameworks = frameworks.Where(x => x.CopyFramework || !String.IsNullOrEmpty(x.CopyBundledAssets));
				// filter frameworks that need to be unzipped before we compile
				IEnumerable<UEBuildFramework> zippedFrameworks = frameworks.Where(x => x.ZipFile != null);

				bool hasEmbeddedFrameworks = false;
				// only look at frameworks that need anything copied into 
				foreach (UEBuildFramework framework in installedFrameworks)
				{
					DirectoryReference? finalFrameworkDir = framework.GetFrameworkDirectory(null, null, logger);
					if (finalFrameworkDir == null)
					{
						continue;
					}
					// the framework may come with FrameworkDir being parent of a .framework with name of Framework.Name
					if (!finalFrameworkDir.HasExtension(".framework") && !finalFrameworkDir.HasExtension(".xcframework"))
					{
						finalFrameworkDir = DirectoryReference.Combine(finalFrameworkDir, framework.Name + ".framework");
					}

					DirectoryReference bundleRootDir = framework.GetFrameworkDirectory(null, null, logger)!;

					if (framework.ZipFile != null)
					{
						if (framework.ZipFile.FullName.EndsWith(".embeddedframework.zip", StringComparison.Ordinal))
						{
							// foo.embeddedframework.zip would have foo.framework inside it, which is what we want to install
							finalFrameworkDir = DirectoryReference.Combine(framework.ZipOutputDirectory!, framework.ZipFile.GetFileNameWithoutAnyExtensions() + ".framework");
							bundleRootDir = framework.ZipOutputDirectory!;
						}
						else
						{
							finalFrameworkDir = framework.ZipOutputDirectory!;
						}
					}

					// set up the CopyBundle to be copied
					if (!String.IsNullOrEmpty(framework.CopyBundledAssets))
					{
						resourcesBuildPhase.AddFolderResource(DirectoryReference.Combine(bundleRootDir, framework.CopyBundledAssets), "Resources");
					}

					if (framework.CopyFramework)
					{
						// A framework whose directory depends on the configuration declares that directory for each one. The project
						// can only hold one path per framework, so the directory becomes a build setting that the xcconfig gives a
						// value per config - Xcode expands build settings in a file reference's path, which is what lets the one copy
						// phase resolve a different framework per configuration. The .framework bundle name stays literal, or Xcode
						// can't tell from the path that it is being asked to copy a framework.
						DirectoryReference embedFrameworkDir = finalFrameworkDir;
						if (framework.ConfigurationDirectories.Count > 0)
						{
							// a configuration the framework leaves out gets the directory the framework was harvested from, so that
							// every configuration has a real directory instead of an empty build setting
							Dictionary<UnrealTargetConfiguration, DirectoryReference> embedDirs = [];
							foreach (UnrealBuildConfig buildConfig in _unrealData.AllConfigs)
							{
								embedDirs[buildConfig.BuildConfig] = framework.ConfigurationDirectories.TryGetValue(buildConfig.BuildConfig, out DirectoryReference? declaredDir)
									? MakeEmbedDirValue(declaredDir)
									: finalFrameworkDir.ParentDirectory!;
							}

							// the name folds characters that a build setting can't hold, and two modules can declare the same
							// framework, so distinct frameworks can want one variable. The last would win and the rest would embed
							// its directory, which is the silent mispackaging this is all here to stop
							string variableName = MakeEmbedDirVariableName(framework.Name);
							if (_perConfigFrameworkDirs.TryGetValue(variableName, out IReadOnlyDictionary<UnrealTargetConfiguration, DirectoryReference>? existingDirs)
								&& !(existingDirs.Count == embedDirs.Count && existingDirs.All(x => embedDirs.TryGetValue(x.Key, out DirectoryReference? embedDir) && embedDir == x.Value)))
							{
								logger.LogWarning("Framework {Name} needs build setting {Variable}, which another framework in this target already set to different per-configuration directories. One of them will be embedded from the wrong directory for every configuration.", framework.Name, variableName);
							}
							_perConfigFrameworkDirs[variableName] = embedDirs;

							// Sanitize.None so the variable survives path normalization
							embedFrameworkDir = new DirectoryReference($"$({variableName})/{finalFrameworkDir.GetDirectoryName()}", DirectoryReference.Sanitize.None);
						}
						else if (finalFrameworkDir.ParentDirectory!.FullName.Split(Path.DirectorySeparatorChar).Contains(XcodeProjectFileGenerator.NativeInfoConfiguration.ToString(), StringComparer.Ordinal))
						{
							// one project covers every configuration, so a path that looks like it depends on the configuration is
							// most likely about to embed the wrong framework into all of them
							logger.LogWarning("Framework {Name} is embedded from {Path}, which contains a directory named after the {Config} configuration, but declares no per-configuration directories, so every configuration will embed this one. Set ModuleRules.Framework.ConfigurationDirectories if this path depends on the configuration.", framework.Name, finalFrameworkDir.ParentDirectory!.FullName, XcodeProjectFileGenerator.NativeInfoConfiguration);
						}

						// both phases share one file reference, and only the Frameworks phase creates it, so it carries the path for
						// both. Linking is unaffected: UBT passes its own per-config -F/-framework flags, and Xcode derives no
						// framework search path from this reference
						string fileRefGuid = XcodeProjectFileGenerator.MakeXcodeGuid();
						embedFrameworks.AddFramework(embedFrameworkDir, fileRefGuid);
						frameworkPhase.AddFramework(embedFrameworkDir, fileRefGuid);

						hasEmbeddedFrameworks = true;
					}
				}

				if (hasEmbeddedFrameworks)
				{
					BuildPhases.Add(embedFrameworks);
					References.Add(embedFrameworks);
					BuildPhases.Add(frameworkPhase);
					References.Add(frameworkPhase);
				}

				// each zipped framework needs to be unzipped in case C++ code needs to compile/link against it - this will add unzip commands
				// to the PreBuild script that is run before anything else happens - note that the ZipDependToken is shared with UBT, so that
				// if a new framework is unzipped, it will dirty any source files in modules that use this framework
				foreach (UEBuildFramework framework in zippedFrameworks)
				{
					string zipIn = Utils.MakePathSafeToUseWithCommandLine(framework.ZipFile!.FullName);
					string zipOut = Utils.MakePathSafeToUseWithCommandLine(framework.ZipOutputDirectory!.FullName);
					// Zip contains folder with the same name, hence ParentDirectory
					string zipOutParent = Utils.MakePathSafeToUseWithCommandLine(framework.ZipOutputDirectory.ParentDirectory!.FullName);
					string zipDependToken = Utils.MakePathSafeToUseWithCommandLine(framework.ExtractedTokenFile!.FullName);

					_unrealData.ExtraPreBuildScriptLines.AddRange(
					[
						// delete any output and make sure parent dir exists
						$"if [ {zipIn} -nt {zipDependToken} ] ",
						$"then",
						$"  [ -d {zipOut} ] &amp;&amp; rm -rf {zipOut}",
						$"  mkdir -p {zipOutParent}",
						// unzip the framework and maybe extra data
						$"  unzip -q -o {zipIn} -d {zipOutParent}",
						$"  touch {zipDependToken}",
						$"fi",
						$"",
					]);
				}
			}
		}

		protected override void WriteExtraTargetProperties(StringBuilder content)
		{
			content.WriteLine($"\t\t\tproductReference = {_productGuid};");
			content.WriteLine($"\t\t\tproductName = \"{_unrealData.ProductName}\";");
		}

		private string? CopyAndWriteEntitlements(ref MetadataItem? entitlementsMetadata, string configDisplayName, bool useEntitlementsForPrograms, DirectoryReference projectOrEngineDir)
		{
			ConfigHierarchy platformGameConfig = ConfigCache.ReadHierarchy(ConfigHierarchyType.Game, _unrealData.ConfigDirectory, Platform);
			platformGameConfig.GetBool("/Script/AppleTargetPlatform.AppleTargetSettings", "bEnableContactsManager", out bool enableContactsManager);

			// programs almost never want entitlements, so handle them specially
			if ((_unrealData.NoEntitlements) || (_unrealData.TargetRules.Type == TargetType.Program && !useEntitlementsForPrograms))
			{
				entitlementsMetadata = null;
			}
			else if(entitlementsMetadata != null && entitlementsMetadata.File != null && enableContactsManager && Platform == UnrealTargetPlatform.Mac)
			{
				// if we are on iOS, IOSExports.cs already handles adding the addressbook entitlement if needed for us
				string buildIntermediateDir = $"{DirectoryReference.Combine(projectOrEngineDir, "Intermediate/Mac")}";
				string targetEntitlements = $"{buildIntermediateDir}/{configDisplayName}-{Path.GetFileName(entitlementsMetadata.XcodeProjectRelative)}";

				Directory.CreateDirectory(buildIntermediateDir);

				File.Copy(entitlementsMetadata.File.FullName, targetEntitlements, true);

				FileInfo fileInfo = new(targetEntitlements);
				fileInfo.IsReadOnly = false;

				Process plutilProcess = new();
				plutilProcess.StartInfo.FileName = "plutil";
				plutilProcess.StartInfo.Arguments = $"-insert \"com\\.apple\\.security\\.personal-information\\.addressbook\" -bool true \"{targetEntitlements}\"";

				Utils.RunLocalProcess(plutilProcess);

				return targetEntitlements;
			}

			return entitlementsMetadata?.XcodeProjectRelative;
		}

		public override void WriteXcconfigFile(ILogger logger)
		{
			// gather general, all-platform, data we are doing to put into the configs
			UnrealBuildConfig buildConfig = BuildConfigList!.BuildConfigs[0].Info;
			TargetRules targetRules = buildConfig.ProjectTarget!.TargetRules!;
			DirectoryReference projectOrEngineDir = _unrealData.UProjectFileLocation?.Directory ?? Unreal.EngineDirectory;

			// point to the shader Engine/Binaries for content only project (sadly, the TargetRules.OutputFile is not filled out)
			bool useEngineDirectory = targetRules.Type == TargetType.Editor || _unrealData.IsContentOnlyProject;
			if (targetRules.BuildEnvironment == TargetBuildEnvironment.Unique)
			{
				// unique build environment editors will put their binaries in the project
				useEngineDirectory = false;
			}

			DirectoryReference configBuildDir = useEngineDirectory ? Unreal.EngineDirectory : projectOrEngineDir;
			if (targetRules.Type == TargetType.Program && targetRules.File!.IsUnderDirectory(Unreal.EngineDirectory))
			{
				configBuildDir = buildConfig.RootDirectory;
			}
			string binariesBaseDir = configBuildDir.GetDirectoryName();

			configBuildDir = DirectoryReference.Combine(configBuildDir, "Binaries", Platform.ToString(), targetRules.ExeBinariesSubFolder);

			MetadataPlatform metadataPlatform;
			string targetPlatformName = Platform.ToString();
			if (targetRules.Type != TargetType.Game && targetRules.Type != TargetType.Program)
			{
				targetPlatformName += targetRules.Type.ToString();
			}

			// get ini file for the platform
			ConfigHierarchy platformIni = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, _unrealData.ConfigDirectory, Platform);

			// settings for all platforms
			bool automaticSigning;
			bool macSignToRunLocally;
			bool useEntitlementsForPrograms;
			string? signingTeam;
			string? signingPrefix;
			string? appCategory;
			string supportedPlatforms;
			string sdkRoot;
			string deploymentTarget;
			string deploymentTargetKey;
			string? signingIdentity = null;
			string? provisioningProfile = null;
			string? supportedDevices = null;
			string? marketingVersion = null;
			string? bundleIdentifier;
			string? applicationDisplayName = null;
			List<string> extraConfigLines = [];

			// get signing settings
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "bUseAutomaticCodeSigning", out automaticSigning);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "bUseEntitlementsForPrograms", out useEntitlementsForPrograms);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "bMacSignToRunLocally", out macSignToRunLocally);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "CodeSigningTeam", out signingTeam);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "CodeSigningPrefix", out signingPrefix);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", $"{Platform}ProvisioningProfile", out provisioningProfile);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", $"{Platform}SigningIdentity", out signingIdentity);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "AppCategory", out appCategory);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "ApplicationDisplayName", out applicationDisplayName);

			if (Platform == UnrealTargetPlatform.Mac)
			{
				// editor vs game metadata
				bool isEditor = _unrealData.TargetRules.Type == TargetType.Editor;
				metadataPlatform = isEditor ? MetadataPlatform.MacEditor : MetadataPlatform.Mac;

				sdkRoot = "macosx";
				supportedPlatforms = "macosx";
				deploymentTargetKey = "MACOSX_DEPLOYMENT_TARGET";
				deploymentTarget = MacToolChainSettings.MinMacDeploymentVersion(_unrealData.TargetRules.Type);
				bundleIdentifier = isEditor ? "com.epicgames.UnrealEditor" : _unrealData.BundleIdentifier;

				platformIni.TryGetValue($"/Script/MacRuntimeSettings.MacRuntimeSettings", "VersionInfo", out marketingVersion);
				if (String.IsNullOrEmpty(marketingVersion))
				{
					marketingVersion = MacToolChain.LoadEngineDisplayVersion();
				}
			}
			else
			{
				metadataPlatform = MetadataPlatform.IOS;

				// get IOS (same as TVOS) BundleID, and if there's a specified plist with a bundleID, use it, as Xcode would warn if they don't match
				bundleIdentifier = _unrealData.BundleIdentifier;

				// short version string
				platformIni.GetString($"/Script/IOSRuntimeSettings.IOSRuntimeSettings", "VersionInfo", out marketingVersion);

				if (Platform == UnrealTargetPlatform.IOS)
				{
					sdkRoot = "iphoneos";
					supportedPlatforms = "iphoneos";

					deploymentTargetKey = "IPHONEOS_DEPLOYMENT_TARGET";
					supportedDevices = _unrealData.IOSProjectSettings!.RuntimeDevices;
					deploymentTarget = _unrealData.IOSProjectSettings.RuntimeVersion;

					// only iphone deals with orientation
					List<string> supportedOrientations = XcodeUtils.GetSupportedOrientations(platformIni);
					extraConfigLines.Add($"INFOPLIST_KEY_UISupportedInterfaceOrientations = " + String.Join(" ", supportedOrientations));

					// iPhone is always Fullscreen, however, an iPad can support SplitView mode (dynamic view resizeing), so check if that's enabled and then add iPad UISupportedInterfaceOrientations
					bool enableSplitView = false;
					platformIni.GetBool("/Script/IOSRuntimeSettings.IOSRuntimeSettings", "bEnableSplitView", out enableSplitView);
					if (enableSplitView)
					{
						extraConfigLines.Add($"INFOPLIST_KEY_UISupportedInterfaceOrientations_iPad = UIInterfaceOrientationLandscapeLeft UIInterfaceOrientationLandscapeRight UIInterfaceOrientationPortrait UIInterfaceOrientationPortraitUpsideDown");
						extraConfigLines.Add($"INFOPLIST_KEY_UIRequiresFullScreen_iPad = false");
					}
				}
				else if (Platform == UnrealTargetPlatform.TVOS) // tvos
				{
					sdkRoot = "appletvos";
					supportedPlatforms = "appletvos"; // appletvsimulator
					deploymentTargetKey = "TVOS_DEPLOYMENT_TARGET";
					supportedDevices = _unrealData.TVOSProjectSettings!.RuntimeDevices;
					deploymentTarget = _unrealData.TVOSProjectSettings.RuntimeVersion;
				}
				else if (Platform == UnrealTargetPlatform.VisionOS)
				{
					sdkRoot = "xros";
					supportedPlatforms = "xrsimulator xros";
					deploymentTargetKey = "XROS_DEPLOYMENT_TARGET";
					supportedDevices = _unrealData.VisionOSProjectSettings!.RuntimeDevices;
					deploymentTarget = _unrealData.VisionOSProjectSettings.RuntimeVersion;

					extraConfigLines.Add($"VALID_ARCHS = arm64");
					extraConfigLines.Add($"ARCHS = arm64");

					// if we are doing immersive with SwiftUI we need a plist key
					bool useSwiftUIMain;
					AppleExports.GetSwiftIntegrationSettings(_unrealData.UProjectFileLocation, _unrealData.TargetRules.Type, Platform, out useSwiftUIMain, out _);
					if (useSwiftUIMain)
					{
						extraConfigLines.Add($"INFOPLIST_KEY_UIApplicationSceneManifest_Generation = YES");
					}
				}
				else
				{
					throw new BuildException($"Unsupported platform {Platform}");
				}
			}

			// get metadata for the platform set above
			MetadataItem plistMetadata = _unrealData.Metadata!.PlistFiles[metadataPlatform];
			// now pull the bundle id's out, as xcode will warn if they don't match (this has to happen after each platform set bundle id above)
			XcodeUtils.FindPlistId(plistMetadata, "CFBundleIdentifier", ref bundleIdentifier);
			// if the user had a ini setting, but also set it in the template plist, the plist one should win (this is only used if we are updating a template plist)
			XcodeUtils.FindPlistId(plistMetadata, "LSApplicationCategoryType", ref appCategory);

			// Seed a default for UE_<PLATFORM>_BUILD_VERSION so CURRENT_PROJECT_VERSION and CFBundleVersion are never empty.
			// xcconfig is last-wins, so when UBT-link has run and produced a Versions.xcconfig the include below overrides this default. 
			Xcconfig!.AppendLine($"UE_{Platform.ToString().ToUpperInvariant()}_BUILD_VERSION = {ReadOnlyBuildVersion.Current.Changelist}.0");

			// include another xcconfig for versions that UBT writes out

			// Blueprint-only projects have Versions.xcconfig in the engine dir, not the project dir because it technically builds UnrealGame.
			// If the project directory has a valid version file (like in code projects), that will be used as the last declared one overrides everything else. 
			// If any of them do not exist, they are skipped. This is why we add both here with "?"
			
			Xcconfig!.AppendLine($"#include? \"{Unreal.EngineDirectory}/Intermediate/Build/Versions.xcconfig\"");

			if (_unrealData.UProjectFileLocation != null)
			{
				Xcconfig!.AppendLine($"#include? \"{_unrealData.UProjectFileLocation.Directory}/Intermediate/Build/Versions.xcconfig\"");
			}
			else
			{
				Xcconfig!.AppendLine($"#include? \"{XcodeProjectFileGenerator.ContentOnlySettingsFile}\"");
			}

			// write out some UE variables that can be used in premade .plist files, etc
			Xcconfig.AppendLine("");
			Xcconfig.AppendLine("// Unreal project-wide variables");
			Xcconfig.AppendLine($"UE_XCODE_BUILD_MODE = Default");
			Xcconfig.AppendLine($"UE_PRODUCT_NAME = {_unrealData.ProductName}");
			Xcconfig.AppendLine($"UE_PRODUCT_NAME_STRIPPED = {_unrealData.ProductName.Replace("_", "", StringComparison.Ordinal).Replace(" ", "", StringComparison.Ordinal)}");
			Xcconfig.AppendLine($"UE_DISPLAY_NAME = {_unrealData.DisplayName}");
			Xcconfig.AppendLine($"UE_SIGNING_PREFIX = {signingPrefix}");
			Xcconfig.AppendLine($"UE_PLATFORM_NAME = {Platform}");
			Xcconfig.AppendLine($"UE_TARGET_NAME = {_unrealData.TargetRules.OriginalName}");
			Xcconfig.AppendLine($"UE_TARGET_PLATFORM_NAME = {targetPlatformName}");
			Xcconfig.AppendLine($"UE_ENGINE_DIR = {Unreal.EngineDirectory}");
			Xcconfig.AppendLine($"UE_BINARIES_DIR = {configBuildDir}");
			Xcconfig.AppendLine($"UE_STAGED_BINARIES_DIR_BASE = {binariesBaseDir}");
			if (_unrealData.UProjectFileLocation != null)
			{
				Xcconfig.AppendLine($"UE_PROJECT_DIR = {_unrealData.UProjectFileLocation.Directory}");
			}

			Xcconfig.AppendLine("");
			Xcconfig.AppendLine("// Constant settings (same for all platforms and targets)");
			Xcconfig.AppendLine("INFOPLIST_OUTPUT_FORMAT = xml");
			Xcconfig.AppendLine("COMBINE_HIDPI_IMAGES = YES");
			Xcconfig.AppendLine("USE_HEADERMAP = NO");
			Xcconfig.AppendLine("ONLY_ACTIVE_ARCH = YES");

			Xcconfig.AppendLine("");
			Xcconfig.AppendLine("// Platform settings");
			Xcconfig.AppendLine($"SUPPORTED_PLATFORMS = {supportedPlatforms}");
			Xcconfig.AppendLine($"SDKROOT = {sdkRoot}");

			if (_unrealData.TargetRules.IOSPlatform.bEnableAddressSanitizer)
			{
				Xcconfig.AppendLine("ENABLE_ADDRESS_SANITIZER = YES");
			}

			// Xcode creates the Build Dir (where the .app is) by combining {SYMROOT}/{CONFIGURATION}{EFFECTIVE_PLATFORM_NAME}, so we set SYMROOT
			// to the Parent directory of the diectory the binary is in, CONFIGURATION to nothing, and EFFECTIVE_PLATFORM_NAME to the directory
			// the binary is in
			Xcconfig.AppendLine("");
			Xcconfig.AppendLine($"// These settings combined will tell Xcode to write to Binaries/{Platform} (instead of something like Binaries/Development-iphoneos)");
			Xcconfig.AppendLine($"SYMROOT = {configBuildDir.ParentDirectory}");
			Xcconfig.AppendLine($"CONFIGURATION = ");
			Xcconfig.AppendLine($"EFFECTIVE_PLATFORM_NAME = {configBuildDir.GetDirectoryName()}");

			if (extraConfigLines.Count > 0)
			{
				Xcconfig.AppendLine("");
				Xcconfig.AppendLine("// Misc settings");
				foreach (string line in extraConfigLines)
				{
					Xcconfig.AppendLine(line);
				}
			}

			Xcconfig.AppendLine("");
			Xcconfig.AppendLine("// Project settings");
			Xcconfig.AppendLine($"TARGETED_DEVICE_FAMILY = {supportedDevices}");
			Xcconfig.AppendLine($"PRODUCT_BUNDLE_IDENTIFIER = {bundleIdentifier}");
			Xcconfig.AppendLine($"{deploymentTargetKey} = {deploymentTarget}");

			Xcconfig.AppendLine("");
			Xcconfig.AppendLine("// Plist settings");
			Xcconfig.AppendLine($"INFOPLIST_FILE = {plistMetadata.XcodeProjectRelative}");
			if (plistMetadata.Mode == MetadataMode.UpdateTemplate)
			{
				bool assetCatalogAllIcons = false;
				string? assetCatalogAlternates = null;
				platformIni.TryGetValue("/Script/IOSRuntimeSettings.IOSRuntimeSettings", "bAssetCatalogAllIcons", out assetCatalogAllIcons);
				platformIni.TryGetValue("/Script/IOSRuntimeSettings.IOSRuntimeSettings", "AssetCatalogAlternates", out assetCatalogAlternates);

				// allow Xcode to generate the final plist file from our input, some INFOPLIST settings and other settings 
				Xcconfig.AppendLine("GENERATE_INFOPLIST_FILE = YES");
				Xcconfig.AppendLine($"ASSETCATALOG_COMPILER_APPICON_NAME = AppIcon");
				string allIcons = assetCatalogAllIcons ? "YES" : "NO";
				Xcconfig.AppendLine($"ASSETCATALOG_COMPILER_INCLUDE_ALL_APPICON_ASSETS = {allIcons}");
				if (!String.IsNullOrEmpty(assetCatalogAlternates))
				{
					Xcconfig.AppendLine($"ASSETCATALOG_COMPILER_ALTERNATE_APPICON_NAMES = {assetCatalogAlternates}");
				}
				Xcconfig.AppendLine($"CURRENT_PROJECT_VERSION = $(UE_{Platform.ToString().ToUpperInvariant()}_BUILD_VERSION)");
				Xcconfig.AppendLine($"MARKETING_VERSION = {marketingVersion}");
				Xcconfig.AppendLine($"INFOPLIST_KEY_LSApplicationCategoryType = {appCategory}");
			}

			// always use default codesigning for Editor, which is for running locally
			if (_unrealData.WriteCodeSigningSettings && _unrealData.TargetRules.Type != TargetType.Editor)
			{
				Xcconfig.AppendLine("");
				Xcconfig.AppendLine("// Code-signing settings");
				Xcconfig.AppendLine("CODE_SIGN_STYLE = " + (automaticSigning ? "Automatic" : "Manual"));
				Xcconfig.AppendLine($"DEVELOPMENT_TEAM = {signingTeam}");

				// Mac has Sign to Run Locally to deal with
				if (Platform == UnrealTargetPlatform.Mac)
				{
					// when set, always use the - identity, that's how Xcode selects "Sign to Run Locally"
					// if it is not set, and Automatic is on, then it will use it's default of "Apple Development", but we don't specify it in case default changes
					if (macSignToRunLocally)
					{
						Xcconfig.AppendLine($"CODE_SIGN_IDENTITY = -");
					}
					else if (!automaticSigning && signingIdentity != null)
					{
						Xcconfig.AppendLine($"CODE_SIGN_IDENTITY = {signingIdentity}");
					}
				}
				else
				{
					if (!automaticSigning)
					{
						// only use profile on IOS
						if (!String.IsNullOrEmpty(provisioningProfile))
						{
							string signingName = GetPlistSigningName(provisioningProfile, _unrealData, logger);
							Xcconfig.AppendLine($"PROVISIONING_PROFILE_SPECIFIER = {signingName}");
						}
						if (signingIdentity != null)
						{
							Xcconfig.AppendLine($"CODE_SIGN_IDENTITY = {signingIdentity}");
						}
					}
				}
			}

			Xcconfig.Write();

			// Now for each config write out the specific settings
			foreach (UnrealBuildConfig config in _unrealData.AllConfigs)
			{
				XcodeBuildConfig? matchedConfig = BuildConfigList!.BuildConfigs.FirstOrDefault(x => x.Info == config);
				if (matchedConfig == null || !config.Supports(Platform))
				{
					continue;
				}

				// hook up the Buildconfig that matches this info to this xcconfig file
				XcconfigFile configXcconfig = matchedConfig.Xcconfig!;

				string executableName = AppleExports.MakeBinaryFileName(config.ExeName, targetRules.DecoratedSeparator, Platform, config.BuildConfig, targetRules.Architectures, targetRules.UndecoratedConfiguration, null);
				string exetuableSubPath = FileReference.Combine(configBuildDir, executableName).MakeRelativeTo(configBuildDir);
				string executableKey = $"UE_{Platform.ToString().ToUpperInvariant()}_EXECUTABLE_NAME";

				// we want to make Foo.app, not FooGame.app, since we added on the target type when making targets
				string perTargetTypeProductName = _unrealData.ProductName;
				if (_unrealData.IsContentOnlyProject && targetRules.Type == TargetType.Game)
				{
					perTargetTypeProductName = _unrealData.UProjectFileLocation!.GetFileNameWithoutAnyExtensions();
				}
				string productName = executableName;
				// content only projects don't want UnrealGame, etc as the ProductName
				if (_unrealData.IsContentOnlyProject && targetRules.Type != TargetType.Editor)
				{
					productName = AppleExports.MakeBinaryFileName(perTargetTypeProductName, targetRules.DecoratedSeparator, Platform, config.BuildConfig, targetRules.Architectures, targetRules.UndecoratedConfiguration, null);
				}

				MetadataItem? entitlementsMetadata = _unrealData.Metadata!.EntitlementsFiles[metadataPlatform];

				// if we have shipping specified, use it instead
				if (config.BuildConfig == UnrealTargetConfiguration.Shipping)
				{
					MetadataItem shippingEntitlementsMetadata = _unrealData.Metadata!.ShippingEntitlementsFiles[metadataPlatform];
					if (shippingEntitlementsMetadata.Mode == MetadataMode.UsePremade)
					{
						entitlementsMetadata = shippingEntitlementsMetadata;
					}
				}

				string? targetEntitlementsFilePath = CopyAndWriteEntitlements(ref entitlementsMetadata, config.DisplayName, useEntitlementsForPrograms, projectOrEngineDir);

				configXcconfig.AppendLine("// pull in the shared settings for all configs for this target");
				configXcconfig.AppendLine($"#include \"{Xcconfig.Name}.xcconfig\"");
				configXcconfig.AppendLine("");
				configXcconfig.AppendLine("// Unreal per-config variables");
				configXcconfig.AppendLine($"UE_TARGET_CONFIG = {config.BuildConfig}");
				foreach ((string variableName, IReadOnlyDictionary<UnrealTargetConfiguration, DirectoryReference> dirs) in _perConfigFrameworkDirs)
				{
					if (dirs.TryGetValue(config.BuildConfig, out DirectoryReference? dir))
					{
						configXcconfig.AppendLine($"{variableName} = {dir.FullName}");
					}
				}
				configXcconfig.AppendLine($"UE_UBT_BINARY_SUBPATH = {exetuableSubPath}");
				configXcconfig.AppendLine($"{executableKey} = {executableName}");
				if (entitlementsMetadata != null && targetEntitlementsFilePath != null && entitlementsMetadata.Mode == MetadataMode.UsePremade)
				{
					configXcconfig.AppendLine($"CODE_SIGN_ENTITLEMENTS = {targetEntitlementsFilePath}");
				}

				// debug settings
				if (config.BuildConfig == UnrealTargetConfiguration.Debug)
				{
					configXcconfig.AppendLine("ENABLE_TESTABILITY = YES");
				}

				if (Platform == UnrealTargetPlatform.Mac)
				{
					// on Mac, we need to name the .app nicely before pushing to App store, otherwise distributing, so use the ini setting if it's there ("Unreal Match 3"), otherwise use the uproject name (ie "Lyra" instead of "LyraGame")
					configXcconfig.AppendLine("");
					configXcconfig.AppendLine($"// this variable trickery will set the proper name for debugging, building, and archiving,");
					configXcconfig.AppendLine($"// where archiving (the '_install' action type) may need a differnet name so it shows up nicely");
					configXcconfig.AppendLine($"// on end-users machines in Finder, Spotlight, etc. The trailing _ on the next line is correct.");

					configXcconfig.AppendLine($"PRODUCT_NAME_ = {productName}");
					configXcconfig.AppendLine($"PRODUCT_NAME_build = $(PRODUCT_NAME_)");
					if (String.IsNullOrEmpty(applicationDisplayName))
					{
						configXcconfig.AppendLine($"PRODUCT_NAME_install = {(_unrealData.UProjectFileLocation == null ? productName : _unrealData.UProjectFileLocation!.GetFileNameWithoutAnyExtensions())}");
					}
					else
					{
						configXcconfig.AppendLine($"PRODUCT_NAME_install = {applicationDisplayName}");
					}

					// this will choose the proper PRODUCT_NAME when archiving vs normal building
					configXcconfig.AppendLine("PRODUCT_NAME = $(PRODUCT_NAME_$(ACTION))");
				}
				else
				{
					configXcconfig.AppendLine($"PRODUCT_NAME = {productName}");
				}

				configXcconfig.Write();
			}
		}
	}
	
	class XcodeAppExtRunTarget : XcodeTarget
	{
		public enum ExtType
		{
			BackgroundAssets,
			NotificationService
		}

		private readonly UnrealData _unrealData;
		private readonly UnrealTargetPlatform _platform;
		private readonly string _targetName;
		private readonly string _appGuid;
		private readonly ExtensionConfig _extConfig;
		
		public XcodeAppExtRunTarget(XcodeProject project, ExtensionConfig? extConfig, string targetName, string appGuid, UnrealTargetPlatform platform, XcodeBuildTarget? buildTarget, XcodeProjectFile projectFile, DirectoryInfo extensionPath, ILogger logger)
			: base(XcodeTarget.Type.App_Ext, project.UnrealData,
				targetName + (XcodeProjectFileGenerator.PerPlatformMode == XcodePerPlatformMode.OneWorkspacePerPlatform ? "" : $"_{platform}"))
		{
			_platform = platform;
			_appGuid = appGuid;
			_targetName = targetName;
			_extConfig = extConfig ?? new ExtensionConfig();
			_unrealData = project.UnrealData;

			BuildConfigList = new XcodeBuildConfigList(platform, Name, project.UnrealData, includeAllPlatformsInConfig: false);
			References.Add(BuildConfigList);

			if (project.UnrealData.IsAppBundle(platform))
			{
				// add all the files to be natively compiled by this target
				XcodeSourcesBuildPhase sourcesBuildPhase = new();
				BuildPhases.Add(sourcesBuildPhase);
				References.Add(sourcesBuildPhase);

				foreach (FileSystemInfo fsi in extensionPath.EnumerateFileSystemInfos().OrderBy(x => x.Name, StringComparer.Ordinal))
				{
					if (fsi.Name.EndsWith(".h", StringComparison.Ordinal) ||
						fsi.Name.StartsWith('.') ||
						fsi.Name.EndsWith(".plist", StringComparison.Ordinal) ||
						fsi.Name.EndsWith(".uappex", StringComparison.Ordinal))
					{
						continue;
					}

					string fileRef = XcodeProjectFileGenerator.MakeXcodeGuid();
					FileReference fr = new(fsi.FullName);
					XcodeSourceFile xcodeSourceFile = new(fr, fr.Directory, fileRef);
					sourcesBuildPhase.AddFile(xcodeSourceFile);
					if (!project.FileCollection._allFiles.Contains(xcodeSourceFile))
					{
						project.FileCollection._allFiles.Add(xcodeSourceFile);
						project.FileCollection._buildableFilesToResponseFile[xcodeSourceFile] = [];
					}
				}
				
				// Use Project.FileCollection rather than AppExtFileList since it's being discarded without being written to the project file collection.
				XcodeResourcesBuildPhase resourcesBuildPhase = new(project.FileCollection);
				BuildPhases.Add(resourcesBuildPhase);
				References.Add(resourcesBuildPhase);

				ProcessFrameworks(resourcesBuildPhase, project, projectFile, logger);
				
				if (!string.IsNullOrEmpty(_extConfig.LocalizationsPath))
				{
					DirectoryReference extLocalizationsDir = DirectoryReference.Combine(_unrealData.ProductDirectory, _extConfig.LocalizationsPath);
					if (DirectoryReference.Exists(extLocalizationsDir))
					{
						foreach (DirectoryReference lprojDir in DirectoryReference.EnumerateDirectories(extLocalizationsDir, "*.lproj").OrderBy(x => x.FullName, StringComparer.Ordinal))
						{
							resourcesBuildPhase.AddFolderResource(lprojDir, "Resources");
							logger.LogInformation("Adding Folder Resource '{Path}' for Extension '{Name}'", lprojDir, targetName);
						}
					}
					else
					{
						logger.LogWarning("Extension '{Name}': LocalizationsPath '{Path}' does not exist.", targetName, extLocalizationsDir.FullName);
					}
				}
				else
				{
					logger.LogInformation("Extension '{Name}' has Null or Empty LocalizationsPath.", targetName);
				}
			}

			if (buildTarget != null)
			{
				AddDependency(buildTarget, project);
			}

			CreateXcconfigFile(project, platform, $"{Name}");
			// create per-config Xcconfig files
			foreach (XcodeBuildConfig config in BuildConfigList.BuildConfigs)
			{
				config.CreateXcconfigFile(project, platform, $"{Name}_{config.Info.DisplayName.Replace(" ", "", StringComparison.Ordinal)}");
			}
		}

		protected void ProcessFrameworks(XcodeResourcesBuildPhase resourcesBuildPhase, XcodeProject project, XcodeProjectFile projectFile, ILogger logger)
		{
			// look up to see if we had cached any Frameworks
			XcodeNativeTargetInfo? nativeTargetInfo = projectFile.GetNativeTargetInfo(_platform);
			if (nativeTargetInfo?.Bundles is IReadOnlyList<UEBuildBundleResource> bundles)
			{
				foreach (UEBuildBundleResource bundle in bundles)
				{
					resourcesBuildPhase.AddFolderResource(new DirectoryReference(bundle.ResourcePath!), "Resources");
				}
			}

			if (nativeTargetInfo?.Frameworks is IReadOnlyList<UEBuildFramework> frameworks)
			{
				// filter frameworks that need to installed into the .app (either the framework or a bundle inside a .zip)
				IEnumerable<UEBuildFramework> installedFrameworks = frameworks.Where(x => x.CopyFramework || !String.IsNullOrEmpty(x.CopyBundledAssets));

				// only look at frameworks that need anything copied into 
				foreach (UEBuildFramework framework in installedFrameworks)
				{
					DirectoryReference? finalFrameworkDir = framework.GetFrameworkDirectory(null, null, logger);
					if (finalFrameworkDir == null)
					{
						continue;
					}

					DirectoryReference bundleRootDir = framework.GetFrameworkDirectory(null, null, logger)!;

					// set up the CopyBundle to be copied
					if (!String.IsNullOrEmpty(framework.CopyBundledAssets))
					{
						resourcesBuildPhase.AddFolderResource(DirectoryReference.Combine(bundleRootDir, framework.CopyBundledAssets), "Resources");
					}
				}
			}
			
			XcodeFrameworkBuildPhase frameworkPhase = new(project.FileCollection);
			foreach (string framework in _extConfig.Frameworks)
			{
				DirectoryReference frameworkRef = new(framework + ".framework");
				string fileRefGuid = XcodeProjectFileGenerator.MakeXcodeGuid();

				frameworkPhase.AddFramework(frameworkRef, fileRefGuid);
			}

			BuildPhases.Add(frameworkPhase);
			References.Add(frameworkPhase);
		}
		
		public override void WriteXcconfigFile(ILogger logger)
		{
			// gather general, all-platform, data we are doing to put into the configs
			UnrealBuildConfig buildConfig = BuildConfigList!.BuildConfigs[0].Info;
			TargetRules targetRules = buildConfig.ProjectTarget!.TargetRules!;
			DirectoryReference projectOrEngineDir = _unrealData.UProjectFileLocation?.Directory ?? Unreal.EngineDirectory;

			// point to the shader Engine/Binaries for content only project (sadly, the TargetRules.OutputFile is not filled out)
			bool useEngineDirectory = targetRules.Type == TargetType.Editor || _unrealData.IsContentOnlyProject;
			if (targetRules.BuildEnvironment == TargetBuildEnvironment.Unique)
			{
				// unique build environment editors will put their binaries in the project
				useEngineDirectory = false;
			}

			DirectoryReference configBuildDir = useEngineDirectory ? Unreal.EngineDirectory : projectOrEngineDir;
			if (targetRules.Type == TargetType.Program && targetRules.File!.IsUnderDirectory(Unreal.EngineDirectory))
			{
				configBuildDir = buildConfig.RootDirectory;
			}
			string binariesBaseDir = configBuildDir.GetDirectoryName();

			configBuildDir = DirectoryReference.Combine(configBuildDir, "Binaries", _platform.ToString(), targetRules.ExeBinariesSubFolder);

			MetadataPlatform metadataPlatform;
			string targetPlatformName = _platform.ToString();
			if (targetRules.Type != TargetType.Game && targetRules.Type != TargetType.Program)
			{
				targetPlatformName += targetRules.Type.ToString();
			}

			// get ini file for the platform
			ConfigHierarchy platformIni = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, _unrealData.ConfigDirectory, _platform);

			// settings for all platforms
			bool automaticSigning;
			bool macSignToRunLocally;
			bool useEntitlementsForPrograms;
			string? signingTeam;
			string? signingPrefix;
			string? appCategory;
			string supportedPlatforms;
			string sdkRoot;
			string deploymentTarget;
			string deploymentTargetKey;
			string? signingIdentity = null;
			string? provisioningProfile = null;
			string? supportedDevices = null;
			string? marketingVersion = null;
			string? bundleIdentifier;
			string? applicationDisplayName = null;
			List<string> extraConfigLines = [];

			// get signing settings
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "bUseAutomaticCodeSigning", out automaticSigning);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "bUseEntitlementsForPrograms", out useEntitlementsForPrograms);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "bMacSignToRunLocally", out macSignToRunLocally);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "CodeSigningTeam", out signingTeam);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "CodeSigningPrefix", out signingPrefix);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", $"{_platform}ProvisioningProfile_{_targetName}", out provisioningProfile);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", $"{_platform}SigningIdentity", out signingIdentity);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "AppCategory", out appCategory);
			platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", "ApplicationDisplayName", out applicationDisplayName);

			// If there's no specific App Extension signing profile, default to the app's profile
			if (String.IsNullOrEmpty(provisioningProfile))
			{
				platformIni.TryGetValue("/Script/MacTargetPlatform.XcodeProjectSettings", $"{_platform}ProvisioningProfile", out provisioningProfile);
			}
			
			if (_platform == UnrealTargetPlatform.Mac)
			{
				// editor vs game metadata
				bool isEditor = _unrealData.TargetRules.Type == TargetType.Editor;
				metadataPlatform = isEditor ? MetadataPlatform.MacEditor : MetadataPlatform.Mac;

				sdkRoot = "macosx";
				supportedPlatforms = "macosx";
				deploymentTargetKey = "MACOSX_DEPLOYMENT_TARGET";
				deploymentTarget = MacToolChainSettings.MinMacDeploymentVersion(_unrealData.TargetRules.Type);
				bundleIdentifier = isEditor ? "com.epicgames.UnrealEditor" : _unrealData.BundleIdentifier;

				platformIni.TryGetValue($"/Script/MacRuntimeSettings.MacRuntimeSettings", "VersionInfo", out marketingVersion);
				if (String.IsNullOrEmpty(marketingVersion))
				{
					marketingVersion = MacToolChain.LoadEngineDisplayVersion();
				}
			}
			else
			{
				metadataPlatform = MetadataPlatform.IOS;

				// get IOS (same as TVOS) BundleID, and if there's a specified plist with a bundleID, use it, as Xcode would warn if they don't match
				bundleIdentifier = _unrealData.BundleIdentifier;

				// short version string
				platformIni.GetString($"/Script/IOSRuntimeSettings.IOSRuntimeSettings", "VersionInfo", out marketingVersion);

				if (_platform == UnrealTargetPlatform.IOS)
				{
					sdkRoot = "iphoneos";
					supportedPlatforms = "iphoneos";
					deploymentTargetKey = "IPHONEOS_DEPLOYMENT_TARGET";
					supportedDevices = _unrealData.IOSProjectSettings!.RuntimeDevices;
					deploymentTarget = _unrealData.IOSProjectSettings.RuntimeVersion;
				}
				else if (_platform == UnrealTargetPlatform.TVOS) // tvos
				{
					sdkRoot = "appletvos";
					supportedPlatforms = "appletvos";
					deploymentTargetKey = "TVOS_DEPLOYMENT_TARGET";
					supportedDevices = _unrealData.TVOSProjectSettings!.RuntimeDevices;
					deploymentTarget = _unrealData.TVOSProjectSettings.RuntimeVersion;
				}
				else if (_platform == UnrealTargetPlatform.VisionOS)
				{
					sdkRoot = "xros";
					supportedPlatforms = "xrsimulator xros";
					deploymentTargetKey = "XROS_DEPLOYMENT_TARGET";
					supportedDevices = _unrealData.VisionOSProjectSettings!.RuntimeDevices;
					deploymentTarget = _unrealData.VisionOSProjectSettings.RuntimeVersion;

					extraConfigLines.Add($"VALID_ARCHS = arm64");
					extraConfigLines.Add($"ARCHS = arm64");

					// if we are doing immersive with SwiftUI we need a plist key
					bool useSwiftUIMain;
					AppleExports.GetSwiftIntegrationSettings(_unrealData.UProjectFileLocation, _unrealData.TargetRules.Type, _platform, out useSwiftUIMain, out _);
					if (useSwiftUIMain)
					{
						extraConfigLines.Add($"INFOPLIST_KEY_UIApplicationSceneManifest_Generation = YES");
					}
				}
				else
				{
					throw new BuildException($"Unsupported platform {_platform}");
				}
			}

			// get metadata for the platform set above
			MetadataItem plistMetadata = _unrealData.Metadata!.PlistFiles[metadataPlatform];
			// now pull the bundle id's out, as xcode will warn if they don't match (this has to happen after each platform set bundle id above)
			XcodeUtils.FindPlistId(plistMetadata, "CFBundleIdentifier", ref bundleIdentifier);
			// if the user had a ini setting, but also set it in the template plist, the plist one should win (this is only used if we are updating a template plist)
			XcodeUtils.FindPlistId(plistMetadata, "LSApplicationCategoryType", ref appCategory);

			// Seed a default for UE_<PLATFORM>_BUILD_VERSION so CURRENT_PROJECT_VERSION and CFBundleVersion are never empty.
			// See the matching comment in the Xcconfig variant above.
			Xcconfig!.AppendLine($"UE_{_platform.ToString().ToUpperInvariant()}_BUILD_VERSION = {ReadOnlyBuildVersion.Current.Changelist}.0");

			// include another xcconfig for versions that UBT writes out
	
			// Blueprint-only projects have Versions.xcconfig in the engine dir, not the project dir
			// If the project directory has a valid version file (like in code projects), that will be used as the last declared one overrides everything else. 
			// If any of them do not exist, they are skipped. This is why we add both here with "?"
			
			Xcconfig!.AppendLine($"#include? \"{Unreal.EngineDirectory}/Intermediate/Build/Versions.xcconfig\"");

			if (_unrealData.UProjectFileLocation != null)
			{
				Xcconfig!.AppendLine($"#include? \"{_unrealData.UProjectFileLocation.Directory}/Intermediate/Build/Versions.xcconfig\"");
			}
			else
			{
				Xcconfig!.AppendLine($"#include? \"{XcodeProjectFileGenerator.ContentOnlySettingsFile}\"");
			}

			// write out some UE variables that can be used in premade .plist files, etc
			Xcconfig.AppendLine("");
			Xcconfig.AppendLine("// Unreal project-wide variables");
			Xcconfig.AppendLine($"UE_XCODE_BUILD_MODE = Default");
			Xcconfig.AppendLine($"UE_PRODUCT_NAME = {Name}");
			Xcconfig.AppendLine($"UE_PRODUCT_NAME_STRIPPED = {Name.Replace("_", "", StringComparison.Ordinal).Replace(" ", "", StringComparison.Ordinal)}");
			Xcconfig.AppendLine($"UE_DISPLAY_NAME = {_unrealData.DisplayName}");
			Xcconfig.AppendLine($"UE_SIGNING_PREFIX = {signingPrefix}");
			Xcconfig.AppendLine($"UE_PLATFORM_NAME = {_platform}");
			Xcconfig.AppendLine($"UE_TARGET_NAME = {_targetName}");
			// Xcconfig.AppendLine($"UE_TARGET_NAME = {UnrealData.TargetRules.OriginalName}");
			Xcconfig.AppendLine($"UE_TARGET_PLATFORM_NAME = {targetPlatformName}");
			Xcconfig.AppendLine($"UE_ENGINE_DIR = {Unreal.EngineDirectory}");
			Xcconfig.AppendLine($"UE_BINARIES_DIR = {configBuildDir}");
			Xcconfig.AppendLine($"UE_STAGED_BINARIES_DIR_BASE = {binariesBaseDir}");
			if (_unrealData.UProjectFileLocation != null)
			{
				Xcconfig.AppendLine($"UE_PROJECT_DIR = {_unrealData.UProjectFileLocation.Directory}");
			}

			Xcconfig.AppendLine("");
			Xcconfig.AppendLine("// Constant settings (same for all platforms and targets)");
			Xcconfig.AppendLine("INFOPLIST_OUTPUT_FORMAT = xml");
			Xcconfig.AppendLine("COMBINE_HIDPI_IMAGES = YES");
			Xcconfig.AppendLine("USE_HEADERMAP = NO");
			Xcconfig.AppendLine("ONLY_ACTIVE_ARCH = YES");
			
			Xcconfig.AppendLine("");
			Xcconfig.AppendLine("// Platform settings");
			Xcconfig.AppendLine($"SUPPORTED_PLATFORMS = {supportedPlatforms}");
			Xcconfig.AppendLine($"SDKROOT = {sdkRoot}");

			// Xcode creates the Build Dir (where the .app is) by combining {SYMROOT}/{CONFIGURATION}{EFFECTIVE_PLATFORM_NAME}, so we set SYMROOT
			// to the Parent directory of the directory the binary is in, CONFIGURATION to nothing, and EFFECTIVE_PLATFORM_NAME to the directory
			// the binary is in
			Xcconfig.AppendLine("");
			Xcconfig.AppendLine($"// These settings combined will tell Xcode to write to Binaries/{_platform} (instead of something like Binaries/Development-iphoneos)");
			Xcconfig.AppendLine($"SYMROOT = {configBuildDir.ParentDirectory}");
			Xcconfig.AppendLine($"CONFIGURATION = ");
			Xcconfig.AppendLine($"EFFECTIVE_PLATFORM_NAME = {configBuildDir.GetDirectoryName()}");

			if (extraConfigLines.Count > 0)
			{
				Xcconfig.AppendLine("");
				Xcconfig.AppendLine("// Misc settings");
				foreach (string line in extraConfigLines)
				{
					// Xcconfig.AppendLine(Line);
				}
			}

			Xcconfig.AppendLine("");
			Xcconfig.AppendLine("// Project settings");
			Xcconfig.AppendLine($"TARGETED_DEVICE_FAMILY = {supportedDevices}");
			Xcconfig.AppendLine($"PRODUCT_BUNDLE_IDENTIFIER = {bundleIdentifier}.{Name}");
			Xcconfig.AppendLine($"{deploymentTargetKey} = {deploymentTarget}");

			Xcconfig.AppendLine("");
			Xcconfig.AppendLine("// Plist settings");
			// Xcconfig.AppendLine($"INFOPLIST_FILE = {PlistMetadata.XcodeProjectRelative}");
			
			DirectoryReference gameDir = _unrealData.UProjectFileLocation?.Directory ?? new DirectoryReference("./");
			Xcconfig.AppendLine($"INFOPLIST_FILE = {gameDir}/Build/IOS/Extensions/{Name}/Info.plist");
			Xcconfig.AppendLine($"INFOPLIST_KEY_CFBundleDisplayName = {Name}");
			if (plistMetadata.Mode == MetadataMode.UpdateTemplate)
			{
				// allow Xcode to generate the final plist file from our input, some INFOPLIST settings and other settings 
				Xcconfig.AppendLine("GENERATE_INFOPLIST_FILE = YES");
				Xcconfig.AppendLine($"CURRENT_PROJECT_VERSION = $(UE_{_platform.ToString().ToUpperInvariant()}_BUILD_VERSION)");
				Xcconfig.AppendLine($"MARKETING_VERSION = {marketingVersion}");
			}

			// always use default codesigning for Editor, which is for running locally
			if (_unrealData.WriteCodeSigningSettings && _unrealData.TargetRules.Type != TargetType.Editor)
			{
				Xcconfig.AppendLine("");
				Xcconfig.AppendLine("// Code-signing settings");
				Xcconfig.AppendLine("CODE_SIGN_STYLE = " + (automaticSigning ? "Automatic" : "Manual"));
				Xcconfig.AppendLine($"DEVELOPMENT_TEAM = {signingTeam}");

				// Mac has Sign to Run Locally to deal with
				if (_platform == UnrealTargetPlatform.Mac)
				{
					// when set, always use the - identity, that's how Xcode selects "Sign to Run Locally"
					// if it is not set, and Automatic is on, then it will use it's default of "Apple Development", but we don't specify it in case default changes
					if (macSignToRunLocally)
					{
						Xcconfig.AppendLine($"CODE_SIGN_IDENTITY = -");
					}
					else if (!automaticSigning && signingIdentity != null)
					{
						Xcconfig.AppendLine($"CODE_SIGN_IDENTITY = {signingIdentity}");
					}
				}
				else
				{
					if (!automaticSigning)
					{
						// only use profile on IOS
						if (!String.IsNullOrEmpty(provisioningProfile))
						{
							string signingName = GetPlistSigningName(provisioningProfile, _unrealData, logger);
							Xcconfig.AppendLine($"PROVISIONING_PROFILE_SPECIFIER = {signingName}");
						}
						if (signingIdentity != null)
						{
							Xcconfig.AppendLine($"CODE_SIGN_IDENTITY = {signingIdentity}");
						}
					}
				}
			}

			Xcconfig.Write();

			// Now for each config write out the specific settings
			foreach (UnrealBuildConfig config in _unrealData.AllConfigs)
			{
				XcodeBuildConfig? matchedConfig = BuildConfigList!.BuildConfigs.FirstOrDefault(x => x.Info == config);
				if (matchedConfig == null || !config.Supports(_platform))
				{
					continue;
				}

				// hook up the Buildconfig that matches this info to this xcconfig file
				XcconfigFile configXcconfig = matchedConfig.Xcconfig!;

				string executableName = Name;
				string executableSubPath = FileReference.Combine(configBuildDir, executableName).MakeRelativeTo(configBuildDir);
				string executableKey = $"UE_{_platform.ToString().ToUpperInvariant()}_EXECUTABLE_NAME";

				// we want to make Foo.app, not FooGame.app, since we added on the target type when making targets
				string perTargetTypeProductName = _unrealData.ProductName;
				if (_unrealData.IsContentOnlyProject && targetRules.Type == TargetType.Game)
				{
					perTargetTypeProductName = _unrealData.UProjectFileLocation!.GetFileNameWithoutAnyExtensions();
				}
				string productName = executableName;
				// content only projects don't want UnrealGame, etc as the ProductName
				if (_unrealData.IsContentOnlyProject && targetRules.Type != TargetType.Editor)
				{
					productName = AppleExports.MakeBinaryFileName(perTargetTypeProductName, targetRules.DecoratedSeparator, _platform, config.BuildConfig, targetRules.Architectures, targetRules.UndecoratedConfiguration, null);
				}

				MetadataItem? entitlementsMetadata = _unrealData.Metadata!.EntitlementsFiles[metadataPlatform];

				// if we have shipping specified, use it instead
				if (config.BuildConfig == UnrealTargetConfiguration.Shipping)
				{
					MetadataItem shippingEntitlementsMetadata = _unrealData.Metadata!.ShippingEntitlementsFiles[metadataPlatform];
					if (shippingEntitlementsMetadata.Mode == MetadataMode.UsePremade)
					{
						entitlementsMetadata = shippingEntitlementsMetadata;
					}
				}

				// programs almost never want entitlements, so handle them specially
				if ((_unrealData.NoEntitlements) || (_unrealData.TargetRules.Type == TargetType.Program && !useEntitlementsForPrograms))
				{
					entitlementsMetadata = null;
				}

				configXcconfig.AppendLine("// pull in the shared settings for all configs for this target");
				configXcconfig.AppendLine($"#include \"{Xcconfig.Name}.xcconfig\"");
				configXcconfig.AppendLine("");
				configXcconfig.AppendLine("// Unreal per-config variables");
				configXcconfig.AppendLine($"UE_TARGET_CONFIG = {config.BuildConfig}");
				configXcconfig.AppendLine($"UE_UBT_BINARY_SUBPATH = {executableSubPath}");
				configXcconfig.AppendLine($"{executableKey} = {executableName}");
				if (entitlementsMetadata != null && entitlementsMetadata.Mode == MetadataMode.UsePremade)
				{
					configXcconfig.AppendLine($"CODE_SIGN_ENTITLEMENTS = {entitlementsMetadata.XcodeProjectRelative}");
				}

				// debug settings
				// Extensions are natively compiled by Xcode, so enable non-optimized builds the following configs
				if (config.BuildConfig == UnrealTargetConfiguration.Debug ||
					config.BuildConfig == UnrealTargetConfiguration.DebugGame ||
					config.BuildConfig == UnrealTargetConfiguration.Development)
				{
					configXcconfig.AppendLine("ENABLE_TESTABILITY = YES");
					configXcconfig.AppendLine("SWIFT_OPTIMIZATION_LEVEL = -Onone");
					configXcconfig.AppendLine("SWIFT_COMPILATION_MODE = incremental");
					configXcconfig.AppendLine("SWIFT_ACTIVE_COMPILATION_CONDITIONS = DEBUG");
					configXcconfig.AppendLine("GCC_OPTIMIZATION_LEVEL = 0");
					configXcconfig.AppendLine("GCC_PREPROCESSOR_DEFINITIONS = $(inherited) DEBUG=1");
					configXcconfig.AppendLine("DEBUG_INFORMATION_FORMAT = dwarf");
					configXcconfig.AppendLine("DEAD_CODE_STRIPPING = NO");
					configXcconfig.AppendLine("COPY_PHASE_STRIP = NO");
					configXcconfig.AppendLine("STRIP_INSTALLED_PRODUCT = NO");
					configXcconfig.AppendLine("STRIP_SWIFT_SYMBOLS = NO");
				}

				if (_platform == UnrealTargetPlatform.Mac)
				{
					// on Mac, we need to name the .app nicely before pushing to App store, otherwise distributing, so use the ini setting if it's there ("Unreal Match 3"), otherwise use the uproject name (ie "Lyra" instead of "LyraGame")
					configXcconfig.AppendLine("");
					configXcconfig.AppendLine($"// this variable trickery will set the proper name for debugging, building, and archiving,");
					configXcconfig.AppendLine($"// where archiving (the '_install' action type) may need a differnet name so it shows up nicely");
					configXcconfig.AppendLine($"// on end-users machines in Finder, Spotlight, etc. The trailing _ on the next line is correct.");

					configXcconfig.AppendLine($"PRODUCT_NAME_ = {productName}");
					configXcconfig.AppendLine($"PRODUCT_NAME_build = $(PRODUCT_NAME_)");
					if (String.IsNullOrEmpty(applicationDisplayName))
					{
						configXcconfig.AppendLine($"PRODUCT_NAME_install = {(_unrealData.UProjectFileLocation == null ? productName : _unrealData.UProjectFileLocation!.GetFileNameWithoutAnyExtensions())}");
					}
					else
					{
						configXcconfig.AppendLine($"PRODUCT_NAME_install = {applicationDisplayName}");
					}

					// this will choose the proper PRODUCT_NAME when archiving vs normal building
					configXcconfig.AppendLine("PRODUCT_NAME = $(PRODUCT_NAME_$(ACTION))");
				}
				else
				{
					configXcconfig.AppendLine($"PRODUCT_NAME = {productName}");
				}

				configXcconfig.Write();
			}
		}
		

		protected override void WriteExtraTargetProperties(StringBuilder content)
		{
			content.WriteLine($"\t\t\tproductReference = {_appGuid};");
			content.WriteLine($"\t\t\tproductName = \"{_targetName}\";");
		}
	}

	class XcodeBuildTarget : XcodeTarget
	{
		public XcodeBuildTarget(XcodeProject project)
			: base(XcodeTarget.Type.Build, project.UnrealData)
		{
			BuildConfigList = new XcodeBuildConfigList(project.Platform, Name, project.UnrealData, includeAllPlatformsInConfig: false);
			References.Add(BuildConfigList);
		}
	}

	class XcodeIndexTarget : XcodeTarget
	{
		private readonly UnrealData _unrealData;

		// just take the Project since it has everything we need, and is needed when adding target dependencies
		public XcodeIndexTarget(XcodeProject project, UnrealTargetPlatform platform)
			: base(XcodeTarget.Type.Index, project.UnrealData)
		{
			_unrealData = project.UnrealData;

			BuildConfigList = new XcodeBuildConfigList(project.Platform, Name, _unrealData, includeAllPlatformsInConfig: false);
			References.Add(BuildConfigList);

			CreateXcconfigFile(project, project.Platform, Name);
			// hook up each buildconfig to this Xcconfig
			BuildConfigList.BuildConfigs.ForEach(x => x.Xcconfig = Xcconfig);

			// add all of the files to be natively compiled by this target
			XcodeSourcesBuildPhase sourcesBuildPhase = new();
			BuildPhases.Add(sourcesBuildPhase);
			References.Add(sourcesBuildPhase);

			foreach (KeyValuePair<XcodeSourceFile, Dictionary<UnrealTargetPlatform, FileReference>> pair in project.FileCollection._buildableFilesToResponseFile)
			{
				// only add files that found a moduleto be part of (since we can't build without the build settings that come from a module)
				if (pair.Value.ContainsKey(platform))
				{
					sourcesBuildPhase.AddFile(pair.Key);
				}
			}
		}

		public override void WriteXcconfigFile(ILogger logger)
		{
			// write out settings that for compiling natively
			Xcconfig!.AppendLine("CLANG_CXX_LANGUAGE_STANDARD = c++20");
			Xcconfig.AppendLine("GCC_WARN_INHIBIT_ALL_WARNINGS = YES");
			Xcconfig.AppendLine("GCC_PRECOMPILE_PREFIX_HEADER = YES");
			Xcconfig.AppendLine("GCC_OPTIMIZATION_LEVEL = 0");
			Xcconfig.AppendLine($"PRODUCT_NAME = {Name}");
			Xcconfig.AppendLine("SYMROOT = build");
			Xcconfig.AppendLine("USE_HEADERMAP = NO");
			Xcconfig.AppendLine("WARNING_CFLAGS = -Wno-c++11-narrowing");
			Xcconfig.Write();
		}
	}

	class XcodeProject : XcodeProjectNode
	{
		// a null platform here means all platforms like the old way
		public UnrealTargetPlatform? Platform;

		// the blob of data coming from unreal that we can pass around
		public UnrealData UnrealData;

		// container for all files and groups
		public XcodeFileCollection FileCollection;

		// Guid for the project node
		public string Guid = XcodeProjectFileGenerator.MakeXcodeGuid();
		private readonly string _provisioningStyle;

		public List<XcodeRunTarget> RunTargets = [];
		public List<XcodeAppExtRunTarget> AppExtRunTargets = [];

		public XcodeBuildConfigList ProjectBuildConfigs;

		public XcodeProject(UnrealTargetPlatform? platform, UnrealData unrealData, XcodeFileCollection fileCollection, XcodeProjectFile projectFile, bool isStubEditor, ILogger logger)
		{
			Platform = platform;
			UnrealData = unrealData;
			FileCollection = fileCollection;

			_provisioningStyle = unrealData.UseAutomaticSigning ? "Automatic" : "Manual";

			// if we are run-only, then we don't need a build target (this is shared between platforms if we are doing multi-target)
			XcodeBuildTarget? buildTarget = null;
			if (!XcodeProjectFileGenerator.GenerateRunOnlyProject && !unrealData.IsStubProject && !isStubEditor)
			{
				buildTarget = new XcodeBuildTarget(this);
			}

			if (!isStubEditor)
			{
				// create one run target for each platform if our platform is null (ie XcodeProjectGenerator.PerPlatformMode is RunTargetPerPlatform)
				List<UnrealTargetPlatform> targetPlatforms = platform == null ? XcodeProjectFileGenerator.XcodePlatforms : [platform.Value];
				foreach (UnrealTargetPlatform targetPlatform in targetPlatforms)
				{
					XcodeRunTarget runTarget = new(this, unrealData.ProductName, unrealData.AllConfigs[0].ProjectTarget!.TargetRules!.Type, targetPlatform, buildTarget, projectFile, logger);
					RunTargets.Add(runTarget);
					References.Add(runTarget);
				}
			}

			ProjectBuildConfigs = new XcodeBuildConfigList(isStubEditor ? null : platform, unrealData.ProductName, unrealData, includeAllPlatformsInConfig: true);
			References.Add(ProjectBuildConfigs);

			// make an indexing target if we aren't just a run-only project, and it has buildable source files
			if (!XcodeProjectFileGenerator.GenerateRunOnlyProject)
			{
				if (platform != null)
				{
					// Per platform project, check if we have files to index for that platform
					if (unrealData.BatchedFiles.TryGetValue(platform.Value, out List<UnrealBatchedFiles>? value) && value.Count > 0)
					{
						XcodeIndexTarget indexTarget = new(this, platform.Value);
						References.Add(indexTarget);
					}
				}
				else
				{
					// Shared platform project, just try to index Mac target
					if (unrealData.BatchedFiles[UnrealTargetPlatform.Mac].Count > 0)
					{
						XcodeIndexTarget indexTarget = new(this, UnrealTargetPlatform.Mac);
						References.Add(indexTarget);
					}
				}
			}
		}

		public override void Write(StringBuilder content)
		{
			content.WriteLine("/* Begin PBXProject section */");

			content.WriteLine(2, $"{Guid} /* Project object */ = {{");
			content.WriteLine(3, "isa = PBXProject;");
			content.WriteLine(3, "attributes = {");
			content.WriteLine(4, "LastUpgradeCheck = 2000;");
			content.WriteLine(4, "ORGANIZATIONNAME = \"Epic Games, Inc.\";");
			content.WriteLine(4, "TargetAttributes = {");
			foreach (XcodeRunTarget runTarget in RunTargets)
			{
				content.WriteLine(5, $"{runTarget.Guid} = {{");
				content.WriteLine(6, $"ProvisioningStyle = {_provisioningStyle};");
				content.WriteLine(5, "};");
			}
			foreach (XcodeAppExtRunTarget runTarget in AppExtRunTargets)
			{
				content.WriteLine(5, $"{runTarget.Guid} = {{");
				content.WriteLine(6, $"ProvisioningStyle = {_provisioningStyle};");
				content.WriteLine(5, "};");
			}
			content.WriteLine(4, "};");
			content.WriteLine(3, "};");
			content.WriteLine(3, $"buildConfigurationList = {ProjectBuildConfigs.Guid} /* Build configuration list for PBXProject \"{ProjectBuildConfigs.TargetName}\" */;");
			content.WriteLine(3, "compatibilityVersion = \"Xcode 8.0\";");
			content.WriteLine(3, "developmentRegion = English;");
			content.WriteLine(3, "hasScannedForEncodings = 0;");
			content.WriteLine(3, "knownRegions = (");
			content.WriteLine(4, "en");
			content.WriteLine(3, ");");
			content.WriteLine(3, $"mainGroup = {FileCollection.MainGroupGuid};");
			// for stub editor projects, we don't have a run target, so we don't have a product folder
			if (RunTargets.Count > 0 || AppExtRunTargets.Count > 0)
			{
				content.WriteLine(3, $"productRefGroup = {FileCollection.GetProductGroupGuid()};");
			}
			content.WriteLine(3, "projectDirPath = \"\";");
			content.WriteLine(3, "projectRoot = \"\";");
			content.WriteLine(3, "targets = (");
			foreach (XcodeTarget target in XcodeProjectNode.GetNodesOfType<XcodeTarget>(this))
			{
				content.WriteLine(4, $"{target.Guid} /* {target.Name} */,");
			}
			content.WriteLine(3, ");");
			content.WriteLine(2, "};");

			content.WriteLine("/* End PBXProject section */");
		}
	}

	/// <summary>
	/// The frameworks, bundle resources and dylibs that the modules of a target add to its .app
	/// </summary>
	/// <param name="Frameworks">The frameworks of the C++ modules, or null if there are none</param>
	/// <param name="Bundles">The bundle resources of the modules, or null if there are none</param>
	/// <param name="Dylibs">The dylibs that are copied next to the executable, or null if there are none</param>
	internal sealed record XcodeNativeTargetInfo(IReadOnlyList<UEBuildFramework>? Frameworks, IReadOnlyList<UEBuildBundleResource>? Bundles, IReadOnlyList<ModuleRules.RuntimeDependency>? Dylibs);

	class XcodeProjectFile : ProjectFile
	{

		/// <summary>
		/// Constructs a new project file object
		/// </summary>
		/// <param name="initFilePath">The path to the project file on disk</param>
		/// <param name="baseDir">The base directory for files within this project</param>
		/// <param name="isForDistribution">True for distribution builds</param>
		/// <param name="forceNoEntitlements">True to force disable entitlements</param>
		/// <param name="bundleID">Override option for bundle identifier</param>
		/// <param name="appName"></param>
		/// <param name="makeProjectPerTarget"></param>
		/// <param name="singleTargetName"></param>
		public XcodeProjectFile(FileReference initFilePath, DirectoryReference baseDir, bool isForDistribution, bool forceNoEntitlements, string bundleID, string appName, bool makeProjectPerTarget, string? singleTargetName)
			: base(initFilePath, baseDir)
		{
			UnrealData = new UnrealData(initFilePath, isForDistribution, forceNoEntitlements, bundleID, appName, makeProjectPerTarget);

			// create the container for all the files that will 
			_sharedFileCollection = new XcodeFileCollection(this);
			FileCollection = _sharedFileCollection;
			_singleTargetName = singleTargetName;
		}

		public UnrealData UnrealData;

		/// <summary>
		///  The PBXPRoject node, root of everything
		/// </summary>
		public Dictionary<XcodeProject, UnrealTargetPlatform?> RootProjects = [];

		private XcodeProjectLegacy.XcodeProjectFile? _legacyProjectFile = null;
		private bool _hasCheckedForLegacy = false;
		private readonly Lock _legacyProjectLock = new();
		public bool HasLegacyProject => _legacyProjectFile != null;

		private readonly ConcurrentDictionary<UnrealTargetPlatform, XcodeNativeTargetInfo> _nativeTargetInfo = new();

		/// <summary>
		/// Gathers the files and generates project sections
		/// </summary>
		private readonly XcodeFileCollection _sharedFileCollection;
		public XcodeFileCollection FileCollection;

		// if set, only this will be written
		private readonly string? _singleTargetName;

		/// <summary>
		/// Allocates a generator-specific source file object
		/// </summary>
		/// <param name="initFilePath">Path to the source file on disk</param>
		/// <param name="initProjectSubFolder">Optional sub-folder to put the file in.  If empty, this will be determined automatically from the file's path relative to the project file</param>
		/// <returns>The newly allocated source file object</returns>
		public override SourceFile? AllocSourceFile(FileReference initFilePath, DirectoryReference? initProjectSubFolder)
		{
			if (initFilePath.GetFileName().StartsWith('.'))
			{
				return null;
			}
			return new XcodeSourceFile(initFilePath, initProjectSubFolder);
		}

		public void ConditionalCreateLegacyProject()
		{
			lock (_legacyProjectLock)
			{
				if (!_hasCheckedForLegacy)
				{
					_hasCheckedForLegacy = true;
					if (ProjectTargets.Count == 0)
					{
						throw new BuildException("Expected to have a target before AddModuleForIntelliSense is called");
					}

					UnrealData.InitializeUProjectFileLocation(this);
					if (AppleExports.CreatingAppOnWindows(UnrealData.UProjectFileLocation))
					{
						_legacyProjectFile = new XcodeProjectLegacy.XcodeProjectFile(ProjectFilePath, BaseDir, UnrealData.ForDistribution, UnrealData.BundleIdentifier, UnrealData.AppName, UnrealData.MakeProjectPerTarget);
						_legacyProjectFile.ProjectTargets.AddRange(ProjectTargets);
						_legacyProjectFile.SourceFiles.AddRange(SourceFiles);
						_legacyProjectFile.IsGeneratedProject = IsGeneratedProject;
						_legacyProjectFile.IsStubProject = IsStubProject;
						_legacyProjectFile.IsForeignProject = IsForeignProject;
					}
				}
			}
		}

		/// <summary>
		/// Sets the native info of the target of this project for a platform, unless the platform has native info already
		/// </summary>
		/// <param name="platform">The platform of the target</param>
		/// <param name="nativeTargetInfo">The native info</param>
		public void AddNativeTargetInfo(UnrealTargetPlatform platform, XcodeNativeTargetInfo nativeTargetInfo)
		{
			_nativeTargetInfo.TryAdd(platform, nativeTargetInfo);
		}

		/// <summary>
		/// Gets the native info of the target of this project for a platform
		/// </summary>
		/// <param name="platform">The platform of the target</param>
		/// <returns>The native info, or null if the platform has none</returns>
		public XcodeNativeTargetInfo? GetNativeTargetInfo(UnrealTargetPlatform platform)
		{
			return _nativeTargetInfo.TryGetValue(platform, out XcodeNativeTargetInfo? nativeTargetInfo) ? nativeTargetInfo : null;
		}

		public override void AddModuleForIntelliSense(UEBuildModuleCPP module, CppCompileEnvironment compileEnvironment)
		{
			ConditionalCreateLegacyProject();

			if (_legacyProjectFile != null)// && Module.Rules.Target.Platform == UnrealTargetPlatform.Mac)
			{
				_legacyProjectFile.AddModuleForIntelliSense(module, compileEnvironment);
				return;
			}

			UnrealData.AddModuleForIntelliSense(module, compileEnvironment);
		}

		/// <inheritdoc/>
		public override void AddToolchainDefinesForIntelliSense(UEBuildModuleCPP module, ToolchainDefines toolchainDefines)
		{
			ConditionalCreateLegacyProject();

			if (_legacyProjectFile != null)
			{
				_legacyProjectFile.AddToolchainDefinesForIntelliSense(module, toolchainDefines);
				return;
			}

			UnrealData.AddToolchainDefinesForIntelliSense(module, toolchainDefines);
		}

		/// <summary>
		/// Generates bodies of all sections that contain a list of source files plus a dictionary of project navigator groups.
		/// </summary>
		private void ProcessSourceFiles()
		{
			// process the files that came from UE/cross-platform land
			SourceFiles.SortBy(x => x.Reference.FullName);

			ConfigHierarchy platformIni = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, UnrealData.ConfigDirectory, UnrealTargetPlatform.Mac);

			IReadOnlyList<string>? excludedDirs;
			if (!platformIni.TryGetValues("/Script/MacTargetPlatform.XcodeProjectSettings", "XCProjectExcludedDirs", out excludedDirs))
			{
				excludedDirs = [];
			}

			Dictionary<DirectoryReference, int> buildFileMap = [];
			foreach (XcodeSourceFile sourceFile in SourceFiles.OfType<XcodeSourceFile>())
			{
				if (!excludedDirs.Any(dir => sourceFile.Reference.IsUnderDirectory(DirectoryReference.Combine(_sharedFileCollection.RootDirectory, dir))))
				{
					// The files were added in parallel, so make their IDs again in path order
					sourceFile.ReplaceGuids(XcodeProjectFileGenerator.MakeXcodeGuid(), XcodeProjectFileGenerator.MakeXcodeGuid());
					_sharedFileCollection.ProcessFile(sourceFile, isForBuild: IsGeneratedProject, isFolder: false, sourceToBuildFileMap: buildFileMap);
				}
			}

			// cache the main group
			_sharedFileCollection.MainGroupGuid = XcodeFileCollection.GetRootGroupGuid(_sharedFileCollection._groups, UnrealData.XcodeProjectFileLocation);

			// filter each file into the appropriate batch
			List<(UnrealTargetPlatform Platform, UnrealBatchedFilesLookup Lookup)> batchLookups = [.. UnrealData.BatchedFiles.Select(x => (x.Key, new UnrealBatchedFilesLookup(x.Value)))];
			foreach (XcodeSourceFile file in _sharedFileCollection._buildableFilesToResponseFile.Keys)
			{
				AddFileToBatch(file, _sharedFileCollection, batchLookups);
			}

			// write out the response files for each batch now that everything is done
			foreach (KeyValuePair<UnrealTargetPlatform, List<UnrealBatchedFiles>> pair in UnrealData.BatchedFiles)
			{
				foreach(UnrealBatchedFiles batch in pair.Value)
				{
					batch.GenerateResponseFile();
				}
			}
		}

		private static void AddFileToBatch(XcodeSourceFile file, XcodeFileCollection fileCollection, List<(UnrealTargetPlatform Platform, UnrealBatchedFilesLookup Lookup)> batchLookups)
		{
			foreach ((UnrealTargetPlatform platform, UnrealBatchedFilesLookup lookup) in batchLookups)
			{
				UnrealBatchedFiles? batch = lookup.Find(file.Reference);
				if (batch != null)
				{
					batch.Files.Add(file);
					fileCollection._buildableFilesToResponseFile[file][platform] = batch.ResponseFile;
				}
			}
		}

		public FileReference ProjectFilePathForPlatform(UnrealTargetPlatform? platform)
		{
			return new FileReference(XcodeUtils.ProjectDirPathForPlatform(UnrealData.XcodeProjectFileLocation, platform).FullName);
		}

		public FileReference PBXFilePathForPlatform(UnrealTargetPlatform? platform)
		{
			return FileReference.Combine(XcodeUtils.ProjectDirPathForPlatform(UnrealData.XcodeProjectFileLocation, platform), "project.pbxproj");
		}

		/// Implements Project interface
		public override bool WriteProjectFile(List<UnrealTargetPlatform> inPlatforms, List<UnrealTargetConfiguration> inConfigurations, PlatformProjectGeneratorCollection platformProjectGenerators, ILogger logger)
		{
			// if we don't want this one, just skip
			if (_singleTargetName != null && !ProjectFilePath.GetFileNameWithoutAnyExtensions().Equals(_singleTargetName, StringComparison.OrdinalIgnoreCase))
			{
				return true;
			}

			ConditionalCreateLegacyProject();

			if (_legacyProjectFile != null)
			{
				return _legacyProjectFile.WriteProjectFile(inPlatforms, inConfigurations, platformProjectGenerators, logger);
			}

			using IDisposable stableGuids = XcodeProjectFileGenerator.BeginStableXcodeGuids(ProjectFilePath);

			if (UnrealData.Initialize(this, inConfigurations, logger) == false)
			{
				// if we failed to initialize, we silently return to move on (it's not an error, it's a project with nothing to do)
				return true;
			}

			// look for an existing project to use as a template (if none found, create one from scratch)
			DirectoryReference buildDirLocation = UnrealData.UProjectFileLocation == null ? Unreal.EngineDirectory : UnrealData.UProjectFileLocation.Directory;
			string existingProjectName = UnrealData.ProductName;
			FileReference templateProject = FileReference.Combine(buildDirLocation, $"Build/IOS/{UnrealData.ProductName}.xcodeproj/project.pbxproj");

			// @todo this for per-platform!
			UnrealData.IsMergingProjects = FileReference.Exists(templateProject);
			UnrealData.WriteCodeSigningSettings = !UnrealData.IsMergingProjects;

			// turn all UE files into internal representation
			ProcessSourceFiles();

			bool success = true;
			foreach (UnrealTargetPlatform? platform in XcodeProjectFileGenerator.WorkspacePlatforms)
			{
				bool addStubEditor = platform != UnrealTargetPlatform.Mac && UnrealData.ProductName == "UnrealEditor";
				// skip the platform if the project has no configurations for it
				if (!addStubEditor && !UnrealData.AllConfigs.Any(x => x.Supports(platform)))
				{
					continue;
				}
				FileReference pbxFilePath = PBXFilePathForPlatform(platform);

				// Each platform's project has its own IDs, so the other platforms cannot change them
				using IDisposable platformGuids = XcodeProjectFileGenerator.BeginStableXcodeGuids(pbxFilePath);

				// now create the xcodeproject elements (project -> target -> buildconfigs, etc)
				FileCollection = new XcodeFileCollection(_sharedFileCollection);
				XcodeProject rootProject = new(platform, UnrealData, FileCollection, this, addStubEditor, logger);
				RootProjects[rootProject] = platform;

				if (FileReference.Exists(templateProject))
				{
					// Merging was removed in CL 23517683 in 2022-12, when adding support for 'modern' Xcode projects.
					continue;
				}
				else
				{
					// write metadata now so we can add them to the FileCollection
					ConditionalWriteMetadataFiles();

					StringBuilder content = new();

					content.WriteLine(0, "// !$*UTF8*$!");
					content.WriteLine(0, "{");
					content.WriteLine(1, "archiveVersion = 1;");
					content.WriteLine(1, "classes = {");
					content.WriteLine(1, "};");
					content.WriteLine(1, "objectVersion = 46;");
					content.WriteLine(1, "objects = {");

					// write out the list of files and groups
					FileCollection.Write(content, platform);

					// now write out the project node and its recursive dependent nodes
					XcodeProjectNode.WriteNodeAndReferences(content, rootProject, logger);

					content.WriteLine(1, "};");
					content.WriteLine(1, $"rootObject = {rootProject.Guid} /* Project object */;");
					content.WriteLine(0, "}");

					// finally write out the pbxproj file!
					success = ProjectFileGenerator.WriteFileIfChanged(pbxFilePath.FullName, content.ToString(), logger) && success;
				}

				bool needScheme = !addStubEditor && XcodeUtils.ShouldIncludeProjectInWorkspace(this);
				if (needScheme)
				{
					if (success)
					{
						string projectName = ProjectFilePathForPlatform(platform).GetFileNameWithoutAnyExtensions();
						string? buildTargetGuid = XcodeProjectNode.GetNodesOfType<XcodeBuildTarget>(rootProject).FirstOrDefault()?.Guid;
						string? indexTargetGuid = XcodeProjectNode.GetNodesOfType<XcodeIndexTarget>(rootProject).FirstOrDefault()?.Guid;
						XcodeSchemeFile.WriteSchemeFile(UnrealData, platform, projectName, rootProject.RunTargets, buildTargetGuid, indexTargetGuid);
					}
				}
				else
				{
					XcodeSchemeFile.CleanSchemeFile(UnrealData, platform);
				}
			}
			return success;
		}

		private void ConditionalWriteMetadataFiles()
		{
			// we now use templates or premade, no writing out here
			foreach (MetadataItem data in UnrealData.Metadata!.PlistFiles.Values)
			{
				if (data.XcodeProjectRelative != null)
				{
					FileCollection.AddFileReference(XcodeProjectFileGenerator.MakeXcodeGuid(), data.XcodeProjectRelative, "explicitFileType", "text.plist", "\"<group>\"", "Metadata");
				}
			}
			foreach (MetadataItem data in UnrealData.Metadata.EntitlementsFiles.Values)
			{
				if (data.XcodeProjectRelative != null && data.Mode == MetadataMode.UsePremade)
				{
					FileCollection.AddFileReference(XcodeProjectFileGenerator.MakeXcodeGuid(), data.XcodeProjectRelative, "explicitFileType", "text.plist", "\"<group>\"", "Metadata");
				}
			}
		}
	}
}
