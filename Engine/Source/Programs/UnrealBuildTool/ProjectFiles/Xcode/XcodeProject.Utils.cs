// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Concurrent;
using System.Text;
using EpicGames.Core;

namespace UnrealBuildTool.XcodeProjectXcconfig
{
	static class StringBuilderExtensions
	{
		public static void WriteLine(this StringBuilder sb, string line = "")
		{
			sb.Append(line);
			sb.Append(ProjectFileGenerator.NewLine);
		}
		public static void WriteLine(this StringBuilder sb, int indent, string line = "")
		{
			sb.Append(new string('\t', indent));
			sb.Append(line);
			sb.Append(ProjectFileGenerator.NewLine);
		}
	}

	static class XcodeUtils
	{
		// null platform means use the old way, with multiple platforms per project
		private static string Suffix(UnrealTargetPlatform? platform)
		{
			return platform == null ? "" : $" ({platform})";
		}

		public static DirectoryReference ProjectDirPathForPlatform(DirectoryReference projectFilePath, UnrealTargetPlatform? platform)
		{
			FileReference projectAsFile = new(projectFilePath.FullName);
			return DirectoryReference.Combine(projectAsFile.Directory, $"{projectAsFile.GetFileNameWithoutExtension()}{Suffix(platform)}{projectAsFile.GetExtension()}");
		}

		private static IEnumerable<UnrealTargetConfiguration> GetSupportedConfigurations()
		{
			return [
				UnrealTargetConfiguration.Debug,
				UnrealTargetConfiguration.DebugGame,
				UnrealTargetConfiguration.Development,
				UnrealTargetConfiguration.Test,
				UnrealTargetConfiguration.Shipping
			];
		}

		public static bool ShouldIncludeProjectInWorkspace(ProjectFile proj)
		{
			// since IOS/TVOS don't have the UnrealEditor project as valid, force it so that we get the source code
			// this is likely temporary until we can put source code into UnrealGame
			if (proj.ProjectFilePath.GetFileNameWithoutAnyExtensions() == "UnrealEditor")
			{
				return true;
			}
			foreach (Project projectTarget in proj.ProjectTargets)
			{
				foreach (UnrealTargetPlatform platform in XcodeProjectFileGenerator.XcodePlatforms)
				{
					foreach (UnrealTargetConfiguration config in GetSupportedConfigurations())
					{
						if (ProjectTargetMatrix.IsValidPlatformAndConfiguration(projectTarget, platform, config))
						{
							return true;
						}
					}
				}
			}

			return false;
		}

		// cache for the below function
		static readonly Dictionary<string, UnrealArchitectures> s_cachedMacProjectArchitectures = [];

		/// <summary>
		/// Returns the Mac architectures that should be configured for the provided target. If the target has a project we'll adhere
		/// to whether it's set as Intel/Universal/Apple unless the type is denied (pretty much just Editor)
		/// 
		/// If the target has no project we'll support allow-listed targets for installed builds and all non-editor architectures 
		/// for source builds. Not all programs are going to compile for Apple Silicon, but being able to build and fail is useful...
		/// </summary>
		/// <param name="targetName">The target we're generatin forg</param>
		/// <param name="inProjectFile">Path to the project file, or null if the target has no project</param>
		/// <returns></returns>
		public static UnrealArchitectures GetSupportedMacArchitectures(string targetName, FileReference? inProjectFile)
		{
			// All architectures supported
			UnrealArchitectures allArchitectures = new([UnrealArch.X64, UnrealArch.Arm64]);

			// Add a way on the command line of forcing a project file with all architectures (there isn't a good way to let this be
			// set and checked where we can access it).
			bool forceAllArchitectures = Environment.GetCommandLineArgs().Contains("AllArchitectures", StringComparer.OrdinalIgnoreCase);

			if (forceAllArchitectures)
			{
				return allArchitectures;
			}

			UnrealArchitectures arches;
			lock (s_cachedMacProjectArchitectures)
			{
				// First time seeing this target?
				if (!s_cachedMacProjectArchitectures.TryGetValue(targetName, out UnrealArchitectures? value))
				{
					value = UnrealArchitectureConfig.ForPlatform(UnrealTargetPlatform.Mac).ProjectSupportedArchitectures(inProjectFile, targetName);
					s_cachedMacProjectArchitectures[targetName] = value;
				}
				arches = value;
			}

			return arches;
		}

		/// <summary>
		/// The PlistBuddy output of each plist file and key that FindPlistId reads. The key holds the size and write time of the file, so a rewritten plist is read again.
		/// </summary>
		static readonly ConcurrentDictionary<(FileReference File, long Length, DateTime LastWriteTimeUtc, string Key), Lazy<string>> s_plistIds = [];

		public static void FindPlistId(MetadataItem plistItem, string key, ref string? bundleId)
		{
			if (plistItem.File == null)
			{
				return;
			}

			FileInfo plistFileInfo = plistItem.File.ToFileInfo();
			if (!plistFileInfo.Exists || plistFileInfo.Length == 0)
			{
				return;
			}

			string identifier = s_plistIds.GetOrAdd((plistItem.File, plistFileInfo.Length, plistFileInfo.LastWriteTimeUtc, key), x => new Lazy<string>(() => Plist($"Print :{x.Key}", x.File.FullName))).Value;

			// handle error
			if (String.IsNullOrEmpty(identifier) || identifier.StartsWith("Print:", StringComparison.Ordinal))
			{
				if (plistItem.Mode == MetadataMode.UsePremade)
				{
					Log.TraceErrorOnce($"Premade .plist file '{plistItem.File}' was found, but it did not contain {key} (Key is missing or value is empty)");
				}
			}
			else
			{
				bundleId = identifier;
			}
		}

		public static string Plist(string command, string plistFile)
		{
			command = command.Replace("\"", "\\\"", StringComparison.Ordinal);
			return Utils.RunLocalProcessAndReturnStdOut("/usr/libexec/PlistBuddy", $"-c \"{command}\" \"{plistFile}\"");
		}

		public static List<string> GetSupportedOrientations(ConfigHierarchy ini)
		{
			List<string> orientations = [];

			bool supported;
			if (ini.TryGetValue("/Script/IOSRuntimeSettings.IOSRuntimeSettings", "bSupportsPortraitOrientation", out supported) && supported)
			{
				orientations.Add("UIInterfaceOrientationPortrait");
			}
			if (ini.TryGetValue("/Script/IOSRuntimeSettings.IOSRuntimeSettings", "bSupportsUpsideDownOrientation", out supported) && supported)
			{
				orientations.Add("UIInterfaceOrientationPortraitUpsideDown");
			}

			ini.TryGetValue("/Script/IOSRuntimeSettings.IOSRuntimeSettings", "PreferredLandscapeOrientation", out string? preferredLandscapeOrientation);
			ini.TryGetValue("/Script/IOSRuntimeSettings.IOSRuntimeSettings", "bSupportsLandscapeLeftOrientation", out bool supportsLandscapeLeft);
			ini.TryGetValue("/Script/IOSRuntimeSettings.IOSRuntimeSettings", "bSupportsLandscapeRightOrientation", out bool supportsLandscapeRight);

			if (supportsLandscapeLeft && preferredLandscapeOrientation == "LandscapeLeft")
			{
				orientations.Add("UIInterfaceOrientationLandscapeLeft");
			}
			if (supportsLandscapeRight)
			{
				orientations.Add("UIInterfaceOrientationLandscapeRight");
			}
			if (supportsLandscapeLeft && preferredLandscapeOrientation != "LandscapeLeft")
			{
				orientations.Add("UIInterfaceOrientationLandscapeLeft");
			}

			return orientations;
		}
	}
}
