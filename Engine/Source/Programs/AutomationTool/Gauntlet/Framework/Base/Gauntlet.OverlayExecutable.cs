// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using AutomationTool;
using EpicGames.Core;
using System;
using System.Collections.Generic;
using System.IO;
using UnrealBuildTool;

namespace Gauntlet
{
	/// <summary>
	/// Manages the overlaying of a development executable over an existing build.
	/// These are useful for testing code changes without needing to re-cook or re-package builds.
	/// To use overlay executables, simply specify -dev on the UAT commandline.
	/// The overlay executable will automatically be applied as long as the following conditions are met
	///		- The build being used supports Overlay executables. See BuildFlags.CanReplaceExecutable
	///		- The development executable's write time is newer than that of the supplied builds write time
	///		- If -DevRoles is given (for example -DevRoles=Server,Client), the role is in that list. Other roles keep the base executable
	/// </summary>
	public class OverlayExecutable
	{
		private string ProjectName;
		private string Flavor;
		private FileReference ProjectFile;
		private UnrealTargetPlatform Platform;
		private UnrealTargetConfiguration Configuration;
		private UnrealTargetRole Role;

		public OverlayExecutable(UnrealSessionRole SessionRole, string ProjectName, FileReference ProjectFile)
			: this(SessionRole.Platform.Value, SessionRole.Configuration, SessionRole.RoleType, ProjectName, ProjectFile, SessionRole.RequiredFlavor)
		{ }

		public OverlayExecutable(UnrealTargetPlatform Platform, UnrealTargetConfiguration Configuration, UnrealTargetRole RoleType,
			string ProjectName, FileReference ProjectFile, string Flavor = "")
		{
			this.ProjectName = ProjectName;
			this.Configuration = Configuration;
			this.Role = RoleType;
			this.Platform = Platform;
			this.Flavor = Flavor;
			this.ProjectFile = ProjectFile;
		}

		/// <summary>
		/// Attempts to get the path to a local executable if it is newer than the base executable
		/// </summary>
		/// <param name="BaseExecutable">The base executable to use if an overlay does not exist</param>
		/// <param name="OverlayExecutable">The executable to run: the overlay, or BaseExecutable when this returns false</param>
		/// <param name="ExtensionOverride">What extension the overlay file should have</param>
		/// <returns>True if a local, newer executable that matches the role's requirements exists</returns>
		/// <exception cref="AutomationException"></exception>
		public bool GetOverlay(string BaseExecutable, out string OverlayExecutable, string ExtensionOverride = null)
		{
			OverlayExecutable = BaseExecutable;

			if (!IsOverlayAllowedForRole(Role))
			{
				Log.Info("Role {Role} is not in -DevRoles. Skipping overlay for this role", Role);
				return false;
			}

			// If no base executable is specified we'll skip the "newer" check and just return a local binary that matches the role
			if (string.IsNullOrEmpty(BaseExecutable))
			{
				throw new AutomationException("Overlay Error: No base executable was specified.");
			}

			if (!File.Exists(BaseExecutable) && !Directory.Exists(BaseExecutable)) // mac/ios apps can be directories
			{
				throw new AutomationException("Overlay Error: Could not find base executable {0}.", BaseExecutable);
			}

			string ModuleName = ProjectName;

			// Start by checking if this executable is a custom module
			bool bIsCustomModule = false;
			string ExecutableModule = Path.GetFileNameWithoutExtension(BaseExecutable);

			// Extract the base module name
			int ModuleIndex = ExecutableModule.IndexOf('-');
			string BaseModuleName = ModuleIndex > 0 ? ExecutableModule.Substring(0, ModuleIndex) : ExecutableModule;

			// Check if this base module name is a registered custom module
			if (UnrealHelpers.CustomModules.ContainsKey(BaseModuleName))
			{
				ModuleName = BaseModuleName;
				bIsCustomModule = true;
			}

			// Ex. /UnrealGame/Binaries/Win64/UnrealClient.exe
			string PlatformBinariesDirectory = Path.Combine(ProjectFile.Directory.FullName, "Binaries", Platform.ToString());
			string ExecutableExtension = string.IsNullOrEmpty(ExtensionOverride) ? Path.GetExtension(BaseExecutable) : ExtensionOverride;

			// Custom modules already have their flavour defined and associated to their module name.
			string ExecutableName = UnrealHelpers.GetExecutableName(ModuleName, Platform, Configuration, Role, bIsCustomModule ? "" : Flavor, string.Empty);
			string PreflightExecutableName = ExecutableName + "-Preflight";

			string LocalExecutable = Path.Combine(PlatformBinariesDirectory, ExecutableName + ExecutableExtension);
			string LocalPreflightExecutable = Path.Combine(PlatformBinariesDirectory, PreflightExecutableName + ExecutableExtension);

			// The platform may join target, platform and configuration with another separator (TargetRules.DecoratedSeparator)
			string DefaultDecoration = $"-{Platform}-{Configuration}";
			int DecorationIndex = ExecutableName.IndexOf(DefaultDecoration);
			if (!File.Exists(LocalExecutable) && !Directory.Exists(LocalExecutable) && DecorationIndex > 0)
			{
				string Separator = GetDecoratedSeparator(ExecutableName.Substring(0, DecorationIndex));
				if (Separator != "-")
				{
					string DecoratedName = ExecutableName.Replace(DefaultDecoration, $"{Separator}{Platform}{Separator}{Configuration}");
					LocalExecutable = Path.Combine(PlatformBinariesDirectory, DecoratedName + ExecutableExtension);
				}
			}

			bool bIsNewer = File.GetLastWriteTime(LocalPreflightExecutable) > File.GetLastWriteTime(BaseExecutable);

			// Prioritize using -Preflight executables, if they exist
			if ((File.Exists(LocalPreflightExecutable) || Directory.Exists(LocalPreflightExecutable)) && (bIsNewer || CommandUtils.IsBuildMachine))
			{
				Log.Info("Applying newer preflight executable as overlay {PreflightExecutable}", LocalPreflightExecutable);
				OverlayExecutable = LocalPreflightExecutable;
				return true;
			}

			if (!File.Exists(LocalExecutable) && !Directory.Exists(LocalExecutable))
			{
				if (CommandUtils.IsBuildMachine)
				{
					throw new AutomationException("Overlay Error: No local executable for {0} exists. Skipping overlay for this role", Platform);
				}
				else
				{
					Log.Verbose("No local executable for {Platform} exists. Skipping overlay for this role", Platform);
				}
				return false;
			}

			bIsNewer = File.GetLastWriteTime(LocalExecutable) > File.GetLastWriteTime(BaseExecutable);

			if (!bIsNewer && !CommandUtils.IsBuildMachine)
			{
				Log.Verbose("Local executable for {Platform} is not newer than base executable. Skipping overlay for this role", Platform);
				return false;
			}

			Log.Info("Applying newer local executable as overlay {LocalExecutable}", LocalExecutable);

			OverlayExecutable = LocalExecutable;
			return true;
		}

		/// <summary>
		/// Gets the separator the platform sets on the target's rules, as staging does. Returns "-" for an unknown target
		/// </summary>
		private string GetDecoratedSeparator(string TargetName)
		{
			ProjectProperties Properties = ProjectUtils.GetProjectProperties(ProjectFile, new List<UnrealTargetPlatform> { Platform }, new List<UnrealTargetConfiguration> { Configuration });
			TargetRules Rules = Properties.Targets.Find(Target => Target.TargetName == TargetName)?.Rules;
			if (Rules == null)
			{
				return "-";
			}

			// These rules are cached and shared, so put the separator back once it is read
			string RulesSeparator = Rules.DecoratedSeparator;
			TargetRules.ValidateMergedTarget(Rules, Platform);
			string Separator = Rules.DecoratedSeparator;
			Rules.DecoratedSeparator = RulesSeparator;
			return Separator;
		}

		private static readonly string[] DevRoleNames = Array.FindAll(Enum.GetNames<UnrealTargetRole>(), Name => Name != nameof(UnrealTargetRole.Unknown));

		public static bool HasDevRoles => !string.IsNullOrWhiteSpace(Globals.Params.ParseValue("DevRoles", null));

		/// <summary>
		/// True when the role may take an overlay: -DevRoles lists it, or -DevRoles is not given.
		/// Throws if -DevRoles holds a name that is not a role.
		/// </summary>
		public static bool IsOverlayAllowedForRole(UnrealTargetRole RoleType)
		{
			string DevRoles = Globals.Params.ParseValue("DevRoles", null);
			if (string.IsNullOrWhiteSpace(DevRoles))
			{
				return true;
			}

			bool bAllowed = false;
			foreach (string DevRole in DevRoles.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
			{
				if (!Array.Exists(DevRoleNames, Name => string.Equals(Name, DevRole, StringComparison.OrdinalIgnoreCase)))
				{
					throw new AutomationException("Overlay Error: -DevRoles has an unknown role '{0}'. Valid roles: {1}", DevRole, string.Join(", ", DevRoleNames));
				}

				if (string.Equals(DevRole, RoleType.ToString(), StringComparison.OrdinalIgnoreCase))
				{
					bAllowed = true;
				}
			}

			return bAllowed;
		}
	}
}
