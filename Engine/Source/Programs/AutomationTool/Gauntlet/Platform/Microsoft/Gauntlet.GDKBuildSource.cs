// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using System.Xml;
using System.Xml.Linq;
using System.Xml.XPath;
using AutomationTool;
using EpicGames.Core;
using Gauntlet;
using UnrealBuildTool;
using UnrealBuildTool.GDK;
using static AutomationTool.CommandUtils;

namespace Gauntlet
{
	/// <summary>
	/// Represents a packaged GDK build that can be installed
	/// </summary>
	public class GDKPackagedBuild : IBuild, IBuildWithDLC
	{
		/// <summary>
		/// Preference Order for this build over other types (loose file)
		/// </summary>
		public int PreferenceOrder { get { return 0; } }

		/// <summary>
		/// GDK supports both features & DLC as separate add-on content mechanisms. Currently only Feature install flows are supported.
		/// </summary>
		public IReadOnlyList<DLCPackage> AvailableDLC => PackageFeatures;

		/// <summary>
		/// Features declared by this package that can be selected at install time.
		/// </summary>
		private List<DLCPackage> PackageFeatures = new List<DLCPackage>();

		/// <summary>
		/// Metadata for this package
		/// </summary>
		public UnrealBuildTool.GDK.GDKGameConfigInfo MetaData { get; protected set; }

		/// <summary>
		/// Flags that represent the properties of this build
		/// </summary>
		public BuildFlags Flags { get; protected set; }

		/// <summary>
		/// Flavor of this build.
		/// </summary>
		public string Flavor => "";

		public bool SupportsAdditionalFileCopy => false;

		/// <summary>
		/// Configuration of the executable in this package
		/// </summary>
		public UnrealTargetConfiguration Configuration { get; protected set; }

		/// <summary>
		/// Architecture of the executable in this package, read from its application id.
		/// The id has the same suffix for ARM64 and ARM64EC, so both read as Arm64. A bootstrap executable reads as X64, though it launches the host's architecture
		/// </summary>
		public UnrealArch Architecture { get; }

		/// <summary>
		/// Platform that this build runs on
		/// </summary>
		public UnrealTargetPlatform Platform { get; private set; }

		/// <summary>
		/// Path of this package
		/// </summary>
		public string PackageFilename;

		private const string LayoutFileSearchPattern = "layout_*.xml";
		private const string FeaturesArgumentPrefix = "/Features=";

		/// <summary>
		/// /Constructor that takes all relevant info
		/// </summary>
		/// <param name="InPlatform"></param>
		/// <param name="InConfig"></param>
		/// <param name="InArchitecture"></param>
		/// <param name="InFlags"></param>
		/// <param name="InPackageFilename"></param>
		/// <param name="InInfo"></param>
		public GDKPackagedBuild(UnrealTargetPlatform InPlatform, UnrealTargetConfiguration InConfig, UnrealArch InArchitecture, BuildFlags InFlags, string InPackageFilename, GDKGameConfigInfo InInfo)
		{
			Platform = InPlatform;
			Configuration = InConfig;
			Architecture = InArchitecture;
			Flags = InFlags | BuildFlags.Packaged;
			MetaData = InInfo;
			PackageFilename = InPackageFilename;
		}

		/// <summary>
		/// Packaged builds can only support Clients
		/// </summary>
		/// <param name="Role"></param>
		/// <returns></returns>
		public bool CanSupportRole(UnrealTargetRole Role)
		{
			return Role.IsClient();
		}

		/// <summary>
		/// Caches the found package feature content as being available.
		/// </summary>
		public void SetAvailableFeatures(IEnumerable<DLCPackage> InPackageFeatures)
		{
			PackageFeatures = InPackageFeatures.ToList();
		}

		/// <summary>
		/// Returns the install arguments that select the requested features, or an empty string if none were requested.
		/// Note that /Features cannot be combined with /Tags.
		/// </summary>
		public static string GetFeatureInstallArguments(IEnumerable<DLCPackage> RequestedDLC)
		{
			if (RequestedDLC == null || !RequestedDLC.Any())
			{
				return string.Empty;
			}

			return FeaturesArgumentPrefix + string.Join(";", RequestedDLC.Select(DLC => DLC.Name));
		}

#region MSIXVC1
		/// <summary>
		/// Reads the installable features declared in the layout file that MSIXVC1 packaging emits alongside a package.
		/// </summary>
		public static List<DLCPackage> MSIXVC1_GetPackageFeaturesFromLayoutXml(string PackageName)
		{
			List<DLCPackage> Features = new List<DLCPackage>();
			string LayoutFile = null;

			try
			{
				string PackageDirectory = Path.GetDirectoryName(PackageName);
				string[] LayoutFiles = string.IsNullOrEmpty(PackageDirectory) ? new string[0] : Directory.GetFiles(PackageDirectory, LayoutFileSearchPattern);

				if (!LayoutFiles.Any())
				{
					Log.Verbose("No {Pattern} file alongside package {Package}. It declares no installable features.", LayoutFileSearchPattern, PackageName);
					return Features;
				}

				LayoutFile = LayoutFiles.FirstOrDefault(Layout => GetPackageFlavorToken(Layout) == GetPackageFlavorToken(PackageName));

				if (string.IsNullOrEmpty(LayoutFile) && LayoutFiles.Length == 1)
				{
					// Nothing else it could describe, so use it even though its name does not line up with the package's.
					LayoutFile = LayoutFiles.First();
					Log.Verbose("Layout file {File} does not share a flavor suffix with package {Package}, but it is the only one present so assuming it describes it.", Path.GetFileName(LayoutFile), PackageName);
				}

				if (string.IsNullOrEmpty(LayoutFile))
				{
					Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "Unable to determine which of {Count} layout files ({Candidates}) describes package {Package}. Its features will not be available to install.", LayoutFiles.Length, string.Join(", ", LayoutFiles.Select(Path.GetFileName)), PackageName);
					return Features;
				}

				XDocument LayoutXML = XDocument.Load(LayoutFile);

				foreach (XElement FeatureNode in LayoutXML.Descendants().Where(Node => Node.Name.LocalName == "Feature"))
				{
					string FeatureId = FeatureNode.Attribute("Id")?.Value;

					if (!string.IsNullOrEmpty(FeatureId))
					{
						// Features are in the main package; so have no location.
						Features.Add(new DLCPackage(FeatureId, null));
					}
				}
			}
			catch (Exception Ex)
			{
				Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "Error reading installable features for package {Package} from {File} : {Exception}, ignoring", PackageName, LayoutFile ?? "(no layout file resolved)", Ex.Message);
			}

			return Features;
		}
		
		/// <summary>
		/// Discover builds from the appxmanifest.xml file that MSIXVC1 packaging emits alongside a package
		/// </summary>
		internal static IEnumerable<T> MSIXVC1_CreateFromAppXManifest<T>(UnrealTargetPlatform InPlatform, string InProjectName, string InPackageName, string InAppxManifestFilename) where T : GDKPackagedBuild
		{
			// Get the package build configuration
			XDocument AppxManifestXML = null;
			try
			{
				AppxManifestXML = XDocument.Load(InAppxManifestFilename);
			}
			catch (Exception Ex)
			{
				Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "Error loading appxmanifest xml in {File} : {Exception}, ignoring", InAppxManifestFilename, Ex.Message);
				return [];
			}

			XNamespace np = AppxManifestXML.Root.GetDefaultNamespace();
			(string AppId, string Binary)[] PackageApplications = (from Application in AppxManifestXML.Descendants(np+"Application")
										let Binary = (string)Application.Attribute("Executable")
										where Binary.Contains(".exe") && Binary.Contains(InProjectName)
										select ((string)Application.Attribute("Id"), Binary)).ToArray();

			if (PackageApplications.Length == 0)
			{
				Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "Unable to parse application binary from appxmanifest {File}, ignoring", InAppxManifestFilename);
				return [];
			}

			GDKGameConfigInfo PackageMetaData = new(Path.GetFileNameWithoutExtension(InPackageName));
			List<DLCPackage> PackageFeatures = MSIXVC1_GetPackageFeaturesFromLayoutXml(InPackageName);
			List<T> Builds = PackageApplications.Select(Application => CreateBuild<T>(InPlatform, InProjectName, InPackageName, Application.Binary, Application.AppId, PackageMetaData, PackageFeatures)).ToList();
			return FinalizeBuildList(Builds);
		}
#endregion

#region MSIXVC2
		/// <summary>
		/// Reads the installable Features declared for an MSIXVC2 package via packageutil's chunkinfo command
		/// </summary>
		internal static List<DLCPackage> MSIXVC2_GetPackageFeaturesFromChunkInfo(string PackageUtilPath, string PackageName)
		{
			List<DLCPackage> Features = new List<DLCPackage>();

			IProcessResult Result = CommandUtils.Run(PackageUtilPath, $"chunkinfo \"{PackageName}\"", Options: ERunOptions.AppMustExist | ERunOptions.NoLoggingOfRunCommand);
			if (Result.ExitCode != 0)
			{
				Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "Failed to read chunkinfo for MSIXVC2 package {Package} - \"{Tool}\" returned {Code}. Its features will not be available to install.", PackageName, PackageUtilPath, Result.ExitCode);
				return Features;
			}

			bool bInFeaturesSection = false;
			foreach (string Line in Result.Output.Replace("\r\n", "\n").Split('\n'))
			{
				string Trimmed = Line.Trim();

				// Top-level section headers (e.g. "Features:", "Recipes:") start at column 0; per-item lines are indented.
				bool bIsSectionHeader = Line.Length > 0 && !char.IsWhiteSpace(Line[0]) && Trimmed.EndsWith(":");
				if (bIsSectionHeader)
				{
					bInFeaturesSection = Trimmed.Equals("Features:", StringComparison.OrdinalIgnoreCase);
					continue;
				}

				if (!bInFeaturesSection || Trimmed.Length == 0 || Trimmed.StartsWith("("))
				{
					continue;
				}

				int ColonIndex = Trimmed.IndexOf(':');
				if (ColonIndex <= 0)
				{
					continue;
				}

				string FeatureName = Trimmed.Substring(0, ColonIndex).Trim();
				if (!FeatureName.Equals("Untagged", StringComparison.OrdinalIgnoreCase))
				{
					// Features are in the main package; so have no location.
					Features.Add(new DLCPackage(FeatureName, null));
				}
			}

			return Features;
		}

		/// <summary>
		/// Discover builds from an MSIXVC2 package by extracting MicrosoftGame.config directly out of it with packageutil's extract command
		/// </summary>
		internal static IEnumerable<T> MSIXVC2_CreateFromPackage<T>(UnrealTargetPlatform InPlatform, string InProjectName, string InPackageName) where T : GDKPackagedBuild
		{
			string PackageUtilPath = Path.Combine(GDKExports.GetGSDKRoot(), "bin", GDKExports.IsMSIXVC2Preview() ? "PackageUtil2.exe" : "PackageUtil.exe");
			string TempExtractDir = Path.Combine(Path.GetTempPath(), Guid.NewGuid().ToString("N"));

			try
			{
				Directory.CreateDirectory(TempExtractDir);

				string CommandLine = $"extract /pd \"{InPackageName}\" /file MicrosoftGame.config /out \"{TempExtractDir}\"";
				IProcessResult Result = CommandUtils.Run(PackageUtilPath, CommandLine, Options: ERunOptions.AppMustExist | ERunOptions.NoLoggingOfRunCommand);
				if (Result.ExitCode != 0)
				{
					Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "Failed to extract MicrosoftGame.config from MSIXVC2 package {Package} - \"{Tool}\" returned {Code}. Ignoring.", InPackageName, PackageUtilPath, Result.ExitCode);
					return [];
				}

				string ExtractedMicrosoftGameConfig = Path.Combine(TempExtractDir, "MicrosoftGame.config");
				if (!File.Exists(ExtractedMicrosoftGameConfig))
				{
					Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "No MicrosoftGame.config found after extracting from MSIXVC2 package {Package}. Ignoring.", InPackageName);
					return [];
				}

				GDKGameConfigInfo PackageMetaData = new(FileReference.FromString(ExtractedMicrosoftGameConfig));
				if (PackageMetaData.IdToExecuatable == null || PackageMetaData.IdToExecuatable.Count == 0)
				{
					Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "Unable to parse application binary from MicrosoftGame.config extracted from {Package}, ignoring", InPackageName);
					return [];
				}

				List<DLCPackage> PackageFeatures = MSIXVC2_GetPackageFeaturesFromChunkInfo(PackageUtilPath, InPackageName);
				List<T> Builds = PackageMetaData.IdToExecuatable.Select(Pair => CreateBuild<T>(InPlatform, InProjectName, InPackageName, Pair.Value, Pair.Key, PackageMetaData, PackageFeatures)).ToList();
				return FinalizeBuildList(Builds);
			}
			catch (Exception Ex)
			{
				// e.g. PackageUtil[2].exe not found on this machine - don't let this take down discovery of every other package in the folder
				Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "Failed to discover MSIXVC2 build from package {Package}: {Exception}. Ignoring.", InPackageName, Ex.Message);
				return [];
			}
			finally
			{
				try
				{
					Directory.Delete(TempExtractDir, true);
				}
				catch (Exception Ex)
				{
					Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "Failed to clean up temporary extraction folder {Folder}: {Exception}", TempExtractDir, Ex.Message);
				}
			}
		}
#endregion

		private static string GetPackageFlavorToken(string FileName)
		{
			string Name = Path.GetFileNameWithoutExtension(FileName);
			int SeparatorIndex = Name.LastIndexOf('_');
			return SeparatorIndex < 0 ? string.Empty : Name.Substring(SeparatorIndex);
		}

		internal static IEnumerable<T> CreateFromPath<T>(UnrealTargetPlatform InPlatform, string InProjectName, string InPath, string InPackageFileRexEx) where T : GDKPackagedBuild
		{
			List<T> DiscoveredBuilds = new List<T>();

			IEnumerable<string> Packages = DirectoryUtils.FindFiles(InPath, new Regex(InPackageFileRexEx));

			foreach (string PackageName in Packages)
			{
				string PackageFilename = Path.GetFileNameWithoutExtension(PackageName);
				string AppxManifestFilename = Path.Combine(Path.GetDirectoryName(PackageName), $"{PackageFilename}_appxmanifest.xml");

				IEnumerable<T> PackageBuilds;
				if (File.Exists(AppxManifestFilename))
				{
					PackageBuilds = MSIXVC1_CreateFromAppXManifest<T>(InPlatform, InProjectName, PackageName, AppxManifestFilename);
				}
				else if (GDKExports.IsMSIXVC2Supported(InPlatform))
				{
					// note: we don't need to worry if they're opted in to MSIXVC2 or not because we're just using the tools to get the package information
					// the MSIXVC2 packageinfo works on all gdk platforms so once it's out of preview we can remove the MSIXVC1 functions
					PackageBuilds = MSIXVC2_CreateFromPackage<T>(InPlatform, InProjectName, PackageName);
				}
				else
				{
					Log.Warning(KnownLogEvents.Gauntlet_BuildDropEvent, "No appxmanifest {File} file for GDK package {Package}. Ignoring.", Path.GetFileName(AppxManifestFilename), PackageName);
					continue;
				}

				DiscoveredBuilds.AddRange(PackageBuilds);
			}

			return DiscoveredBuilds;
		}

		/// <summary>
		/// Builds a single T from one discovered package binary, sharing the config-detection/flags/instantiation
		/// logic regardless of which manifest format (AppxManifest.xml or MicrosoftGame.config) it came from.
		/// </summary>
		internal static T CreateBuild<T>(UnrealTargetPlatform InPlatform, string InProjectName, string InPackageName, string InBinaryFileName, string InAppId, GDKGameConfigInfo InPackageMetaData, List<DLCPackage> InPackageFeatures) where T : GDKPackagedBuild
		{
			string PackageBinaryFileName = Path.GetFileName(InBinaryFileName);

			UnrealTargetConfiguration UnrealConfig = UnrealHelpers.GetConfigurationFromExecutableName(InProjectName, PackageBinaryFileName);

			// A single-configuration package launches a bootstrap executable whose name has no configuration suffix (e.g. LyraGame.exe),
			// so the name reads as Development or not at all. The application id still ends with the configuration (e.g. AppLyraTest).
			if ((UnrealConfig == UnrealTargetConfiguration.Unknown || UnrealConfig == UnrealTargetConfiguration.Development)
				&& !string.IsNullOrEmpty(InAppId)
				&& GDKGameConfigInfo.TryGetConfigurationFromAppId(InAppId, out UnrealTargetConfiguration AppIdConfig)
				&& AppIdConfig != UnrealConfig)
			{
				Log.Verbose("Using configuration {AppIdConfig} from application id {AppId} instead of {FileNameConfig} from executable {Executable} in package {Package}", AppIdConfig, InAppId, UnrealConfig, PackageBinaryFileName, InPackageName);
				UnrealConfig = AppIdConfig;
			}

			// ARM64 targets are identified via appid suffix
			UnrealArch Architecture = UnrealArch.X64;
			if (!string.IsNullOrEmpty(InAppId) && GDKGameConfigInfo.IsArm64AppId(InAppId))
			{
				Architecture = UnrealArch.Arm64;
			}

			// all builds are packaged and can be launched with any command line
			BuildFlags Flags = BuildFlags.Packaged | BuildFlags.CanReplaceCommandLine;

			// flag as content only if we're using UnrealGame.exe
			if (PackageBinaryFileName.Equals("UnrealGame.exe", StringComparison.OrdinalIgnoreCase))
			{
				Flags |= BuildFlags.ContentOnlyProject;
			}

			T DiscoveredBuild = Activator.CreateInstance(typeof(T), InPlatform, UnrealConfig, Architecture, Flags, InPackageName, InPackageMetaData) as T;
			DiscoveredBuild.SetAvailableFeatures(InPackageFeatures);
			return DiscoveredBuild;
		}

		/// <summary>
		/// Removes the builds of one package that this machine would not launch.
		/// A package made with -NoBootstrapExe and several architectures has one executable per configuration and architecture.
		/// The bootstrap executable would run the ARM64 one on an ARM64 host, and the x64 one otherwise
		/// </summary>
		internal static List<T> FinalizeBuildList<T>(List<T> InBuilds) where T : GDKPackagedBuild
		{
			return FinalizeBuildList(InBuilds, UnrealArch.Host.Value);
		}

		/// <summary>
		/// Removes the builds of one package that a machine of the given architecture would not launch. See FinalizeBuildList(InBuilds)
		/// </summary>
		internal static List<T> FinalizeBuildList<T>(List<T> InBuilds, UnrealArch InHostArchitecture) where T : GDKPackagedBuild
		{
			HashSet<UnrealTargetConfiguration> HostConfigurations = InBuilds.Where(Build => Build.Architecture.bIsX64 == InHostArchitecture.bIsX64).Select(Build => Build.Configuration).ToHashSet();
			return InBuilds.FindAll(Build => Build.Architecture.bIsX64 == InHostArchitecture.bIsX64 || !HostConfigurations.Contains(Build.Configuration));
		}
	}

	/// <summary>
	/// A build source for GDK that finds and returns packaged builds
	/// </summary>
	public abstract class GDKPackagedBuildSource : IFolderBuildSource
	{
		protected UnrealTargetPlatform Platform { get; set; }

		protected string DirectorySearchPattern { get; set; }

		public string BuildName { get; private set; }

		public string PackageFileExtension { get; protected set; }

		public string PackageSuffix { get; protected set; }

		/// <summary>
		/// Regular expression for standard GDK package file name - [PackageName][Suffix].[Extension]
		/// </summary>
		public string PackageFileRexEx { get { return GDKGameConfigInfo.PackageIdentityRegEx + PackageSuffix + "." + PackageFileExtension + "$"; } }


		/// <summary>
		/// Platforms we can support
		/// </summary>
		/// <param name="InPlatform"></param>
		public bool CanSupportPlatform(UnrealTargetPlatform InPlatform)
		{
			return InPlatform == Platform;
		}

		protected GDKPackagedBuildSource( UnrealTargetPlatform InPlatform, string InPackageFileExtension, string InDirectorySearchPattern, string InBuildName, string InPackageSuffix = "")
		{
			Platform = InPlatform;
			PackageFileExtension = InPackageFileExtension;
			DirectorySearchPattern = InDirectorySearchPattern;
			BuildName = InBuildName;
			PackageSuffix = InPackageSuffix;
		}

		/// <summary>
		/// Find all builds at the specified path, recursing as specified
		/// </summary>
		/// <param name="InProjectName"></param>
		/// <param name="InPath"></param>
		/// <param name="MaxRecursion"></param>
		/// <returns></returns>
		public virtual List<IBuild> GetBuildsAtPath(string InProjectName, string InPath, int MaxRecursion = 3)
		{
			return GetBuildsAtPath<GDKPackagedBuild>(InProjectName, InPath, MaxRecursion);

		}

		internal List<IBuild> GetBuildsAtPath<T>(string InProjectName, string InPath, int MaxRecursion = 3) where T : GDKPackagedBuild
		{
			List<IBuild> Builds = new List<IBuild>();

			// Check if the platform name is in the path. If so we'll search from here
			bool IsInPlatformFolder = DirectoryUtils.PathContainsComponent(InPath, Platform.ToString(), true);

			IEnumerable<DirectoryInfo> RootFolders = null;

			if (IsInPlatformFolder)
			{
				RootFolders = new DirectoryInfo[] { new DirectoryInfo(InPath) };
			}
			else
			{
				// find all the top level subdirectories that match this platform
				RootFolders = DirectoryUtils.FindMatchingDirectories(InPath, DirectorySearchPattern);
			}

			// Find all matching files
			IEnumerable<FileInfo> PackageFiles = RootFolders.SelectMany(D => DirectoryUtils.FindMatchingFiles(D.FullName, PackageFileRexEx, MaxRecursion));

			// Now try to create something out of their locations.
			foreach (string PackageDirectory in PackageFiles.Select(Package => Package.DirectoryName).Distinct(StringComparer.OrdinalIgnoreCase))
			{
				var FoundBuilds = GDKPackagedBuild.CreateFromPath<T>(Platform, InProjectName, PackageDirectory, PackageFileRexEx);
				Builds.AddRange(FoundBuilds);
			}			

			return Builds;
		}
	}
}
