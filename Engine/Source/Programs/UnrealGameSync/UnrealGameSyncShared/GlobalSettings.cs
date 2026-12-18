// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using EpicGames.Core;
using Microsoft.Extensions.Logging;

namespace UnrealGameSync
{
	/// <summary>
	/// A line of the combined sync filter, along with a description of the setting that produced it.
	/// </summary>
	public readonly record struct SyncFilterLine(string Line, string Source);

	public class FilterSettings
	{
		public List<Guid> IncludeCategories { get; init; } = new List<Guid>();
		public List<Guid> ExcludeCategories { get; init; } = new List<Guid>();
		public List<string> View { get; init; } = new List<string>();
		public bool? AllProjects { get; set; }
		public bool? LocalProjects { get; set; }
		public bool? AllProjectsInSln { get; set; }
		public bool? UprojectSpecificSln { get; set; }

		public void Reset()
		{
			IncludeCategories.Clear();
			ExcludeCategories.Clear();
			View.Clear();
			AllProjects = null;
			LocalProjects = null;
			AllProjectsInSln = null;
			UprojectSpecificSln = null;
		}

		public void SetCategories(Dictionary<Guid, bool> categories)
		{
			IncludeCategories.Clear();
			IncludeCategories.AddRange(categories.Where(x => x.Value).Select(x => x.Key));

			ExcludeCategories.Clear();
			ExcludeCategories.AddRange(categories.Where(x => !x.Value).Select(x => x.Key));
		}

		public Dictionary<Guid, bool> GetCategories()
		{
			Dictionary<Guid, bool> categories = new Dictionary<Guid, bool>();
			foreach (Guid includeCategory in IncludeCategories)
			{
				categories[includeCategory] = true;
			}
			foreach (Guid excludeCategory in ExcludeCategories)
			{
				categories[excludeCategory] = false;
			}
			return categories;
		}
	}

	/// <summary>
	/// Per-user post-sync tool (mirror of the project Sync.Step format). Unlike
	/// project steps, these run even when the sync ends in FilesToResolve — they
	/// target on-disk side effects of the file transfer itself. Supports
	/// $(SyncedFileNames) which materializes a temp file listing the added/
	/// updated/deleted client paths from this sync.
	/// </summary>
	public class UserPostSyncStep
	{
		public string FileName { get; set; } = "";
		public string Arguments { get; set; } = "";
	}

	/// <summary>
	/// The Lore mirror of a depot's streams, or of one stream (see UnrealGameSync.Lore.LoreWorkspace.GetConfiguredRemote)
	/// </summary>
	public class LoreMirrorSettings
	{
		// A depot name (Depot) for all its streams, or a stream path (//Depot/Dev-Secure) for one stream, which wins over its depot's
		public string Depot { get; set; } = "";
		public string Remote { get; set; } = "";
	}

	public class GlobalSettings
	{
		public string? LatestVersion { get; set; }
		public DateTime LastVersionCheck { get; set; }
		public PerforceSyncOptions Perforce { get; set; } = new PerforceSyncOptions();
		public FilterSettings Filter { get; set; } = new FilterSettings();
		public bool AutoResolveConflicts { get; set; } = true;
		public bool AlwaysClobberFiles { get; set; } = false;
		public bool AlwaysDeleteFiles { get; set; } = false;
		public bool PreferSlnx { get; set; } = false;
		public bool PreferSlnf { get; set; } = false;
		public List<UserPostSyncStep> PostSyncSteps { get; init; } = new List<UserPostSyncStep>();

		public bool LogSyncRecords { get; set; } = false;

		// Lore mode (UnrealGameSync.Lore) is offered only when enabled; workspaces already in Lore mode keep working either way
		public bool EnableLoreMode { get; set; } = false;

		// Lore mirrors by depot or stream; a stream's wins, then a project's [Lore] +StreamRemote= for the stream, then a depot's, then a
		// project's [Lore] Remote=
		public List<LoreMirrorSettings> LoreMirrors { get; init; } = new List<LoreMirrorSettings>();

		// After each Lore sync, record the files Lore wrote at the sync's changelist in Perforce's have table, so checkouts get the right
		// base (see UnrealGameSync.Lore.LoreSyncedRecords). Not read yet: always on until Lore mode supports workspaces detached from Perforce.
		public bool LoreKeepPerforceInSync { get; set; } = true;
	}

	public class GlobalSettingsFile
	{
		public FileReference File { get; }
		public GlobalSettings Global { get; }

		// The global settings as this process last read or wrote the file, so changes another process saves meanwhile aren't lost
		// (SettingsFileMerge)
		readonly SettingsFileBaseline _baseline = new SettingsFileBaseline();
		readonly object _lockObject = new object();

		// File.Exists also returns false on access errors. Only a missing file permits importing defaults.
		internal static T? ReadOptionalSettings<T>(FileReference file) where T : class
		{
			try
			{
				return Utility.LoadJson<T>(file) ?? throw new InvalidDataException("Expected a settings object.");
			}
			catch (Exception ex) when (ex is FileNotFoundException or DirectoryNotFoundException)
			{
				return null;
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or InvalidDataException or JsonException or InvalidOperationException)
			{
				throw new UserErrorException($"Unable to read settings from {file}: {ex.Message}");
			}
		}

		public UserProjectSettings FindOrAddProjectSettings(ProjectInfo projectInfo, UserWorkspaceSettings settings, ILogger logger)
			=> LoadProjectSettings(projectInfo, settings, logger);

		/// <summary>Reads existing settings or imports legacy defaults without creating any files.</summary>
		public UserProjectSettings ReadProjectSettings(ProjectInfo projectInfo, UserWorkspaceSettings settings)
			=> LoadProjectSettings(projectInfo, settings, null);

		UserProjectSettings LoadProjectSettings(ProjectInfo projectInfo, UserWorkspaceSettings settings, ILogger? saveLogger)
		{
			FileReference configFile;
			if (projectInfo.LocalFileName.HasExtension(".uprojectdirs"))
			{
				configFile = FileReference.Combine(UserSettings.GetConfigDir(settings.RootDir), "project.json");
			}
			else
			{
				configFile = FileReference.Combine(UserSettings.GetConfigDir(settings.RootDir), $"project_{projectInfo.LocalFileName.GetFileNameWithoutExtension()}.json");
			}

			if (saveLogger != null)
			{
				UserSettings.CreateConfigDir(configFile.Directory);
			}

			UserProjectSettings? projectSettings;
			if (!UserProjectSettings.TryLoad(configFile, out projectSettings, strict: saveLogger == null))
			{
				projectSettings = new UserProjectSettings(configFile);
				ImportProjectSettings(projectInfo, projectSettings);
				if (saveLogger != null)
				{
					projectSettings.Save(saveLogger);
				}
				else
				{
					// Save normally stamps imported settings before preset migration.
					projectSettings.Version = UserProjectSettings.CurrentVersion();
				}
			}
			return projectSettings;
		}

		protected virtual void ImportProjectSettings(ProjectInfo projectInfo, UserProjectSettings projectSettings)
		{
		}

		protected virtual void ImportWorkspaceSettings(DirectoryReference rootDir, string clientName, string branchPath, UserWorkspaceSettings workspaceSettings)
		{
		}

		protected virtual void ImportWorkspaceState(DirectoryReference rootDir, string clientName, string branchPath, WorkspaceState workspaceState)
		{
		}

		public GlobalSettingsFile(FileReference file, GlobalSettings global)
		{
			File = file;
			Global = global;
			if (FileReference.Exists(file))
			{
				SettingsFileMerge.Record(_baseline, file, global);
			}
		}

		/// <summary>
		/// Picks up the changes another process (eg. 'ugs filter -Global' from the command line) saved to the global settings file since this
		/// one last read or wrote it; what this process changed since stays as it is. Returns whether the settings changed.
		/// </summary>
		public bool ReloadIfChanged()
		{
			lock (_lockObject)
			{
				return SettingsFileMerge.Reload(File, Global, _baseline, Array.Empty<string>());
			}
		}

		public static GlobalSettingsFile Create(FileReference file)
		{
			GlobalSettings? data;
			if (!Utility.TryLoadJson(file, out data))
			{
				data = new GlobalSettings();
			}
			return new GlobalSettingsFile(file, data);
		}

		public virtual bool Save(ILogger logger)
		{
			try
			{
				lock (_lockObject)
				{
					SettingsFileMerge.Save(File, Global, _baseline, Array.Empty<string>());
				}
				return true;
			}
			catch (Exception ex)
			{
				logger.LogError(ex, "Unable to save {File}: {Message}", File, ex.Message);
				return false;
			}
		}

		public bool Save(ILogger logger, FileReference globalSettingsJsonFile)
		{
			try
			{
				Utility.SaveJson(globalSettingsJsonFile, Global);
				return true;
			}
			catch (Exception ex)
			{
				logger.LogError(ex, "Unable to save {File}: {Message}", globalSettingsJsonFile, ex.Message);
				return false;
			}
		}

		public WorkspaceStateWrapper FindOrAddWorkspaceState(UserWorkspaceSettings settings)
		{
			return FindOrAddWorkspaceState(settings.RootDir, settings.ClientName, settings.BranchPath);
		}

		public WorkspaceStateWrapper FindOrAddWorkspaceState(DirectoryReference rootDir, string clientName, string branchPath)
		{
			return new WorkspaceStateWrapper(rootDir, () =>
			{
				WorkspaceState state = new WorkspaceState();
				ImportWorkspaceState(rootDir, clientName, branchPath, state);
				return state;
			});
		}

		public WorkspaceStateWrapper FindOrAddWorkspaceState(ProjectInfo projectInfo, UserWorkspaceSettings settings)
		{
			WorkspaceStateWrapper wrapper = FindOrAddWorkspaceState(projectInfo.LocalRootPath, projectInfo.ClientName, projectInfo.BranchPath);
			wrapper.Modify(x => x.UpdateCachedProjectInfo(projectInfo, settings.LastModifiedTimeUtc));
			return wrapper;
		}

		public UserWorkspaceSettings FindOrAddWorkspaceSettings(DirectoryReference rootDir, string? serverAndPort, string? userName, string clientName, string branchPath, string projectPath, string localPath, ILogger logger)
		{
			ProjectInfo.ValidateBranchPath(branchPath);
			ProjectInfo.ValidateProjectPath(projectPath);

			UserWorkspaceSettings? settings;
			if (!UserWorkspaceSettings.TryLoad(rootDir, out settings) && !(Lore.LoreWorkspaceBackup.TryRestore(rootDir, clientName, logger) && UserWorkspaceSettings.TryLoad(rootDir, out settings)))
			{
				settings = new UserWorkspaceSettings();
				settings.RootDir = rootDir;
				ImportWorkspaceSettings(rootDir, clientName, branchPath, settings);
			}

			settings.Init(serverAndPort, userName, clientName, branchPath, projectPath, localPath);
			settings.Save(logger);

			return settings;
		}

		public static string[] GetCombinedSyncFilter(
			Dictionary<Guid, WorkspaceSyncCategory> uniqueIdToFilter,
			string roleName,
			IDictionary<string, Preset> roles,
			FilterSettings globalFilter,
			FilterSettings workspaceFilter,
			ConfigSection? perforceSection)
		{
			return GetCombinedSyncFilterLines(uniqueIdToFilter, roleName, roles, globalFilter, workspaceFilter, perforceSection).Select(x => x.Line).ToArray();
		}

		public static List<SyncFilterLine> GetCombinedSyncFilterLines(
			Dictionary<Guid, WorkspaceSyncCategory> uniqueIdToFilter,
			string roleName,
			IDictionary<string, Preset> roles,
			FilterSettings globalFilter,
			FilterSettings workspaceFilter,
			ConfigSection? perforceSection)
		{
			List<SyncFilterLine> lines = new List<SyncFilterLine>();
			AddViewLines(lines, globalFilter.View, "Global View");
			AddViewLines(lines, workspaceFilter.View, "Workspace View");

			if (roles.TryGetValue(roleName, out Preset? role))
			{
				foreach (string roleView in role.Views)
				{
					lines.Add(new SyncFilterLine(roleView, $"Preset View: {role.Name}"));
				}
			}

			Dictionary<Guid, bool> globalCategoryIdToSetting = globalFilter.GetCategories();
			Dictionary<Guid, bool> workspaceCategoryIdToSetting = workspaceFilter.GetCategories();

			HashSet<Guid> enabled = new HashSet<Guid>();
			foreach (WorkspaceSyncCategory filter in uniqueIdToFilter.Values)
			{
				bool enable = filter.Enable;

				if (globalCategoryIdToSetting.TryGetValue(filter.UniqueId, out bool globalEnable))
				{
					enable = globalEnable;
				}

				if (workspaceCategoryIdToSetting.TryGetValue(filter.UniqueId, out bool workspaceEnable))
				{
					enable = workspaceEnable;
				}	

				// role override anything set at the global or workspace level
				if (role != null)
				{
					if (role.Categories.TryGetValue(filter.UniqueId, out RoleCategory? roleCategory))
					{
						enable = roleCategory.Enabled;
					}
				}
				
				if (enable)
				{
					EnableFilter(filter.UniqueId, enabled, uniqueIdToFilter);
				}
			}

			foreach (WorkspaceSyncCategory filter in uniqueIdToFilter.Values.OrderBy(x => x.Name))
			{
				if (!enabled.Contains(filter.UniqueId))
				{
					foreach (string path in filter.Paths.Select(x => "-" + x.Trim()))
					{
						lines.Add(new SyncFilterLine(path, $"Category: {filter.Name}"));
					}
				}
			}

			if (perforceSection != null)
			{
				IEnumerable<string> additionalPaths = perforceSection.GetValues("AdditionalPathsToSync", Array.Empty<string>());
				lines.AddRange(additionalPaths.Select(x => new SyncFilterLine(x, "Project Config: Perforce.AdditionalPathsToSync")));
			}

			return lines;
		}

		static void AddViewLines(List<SyncFilterLine> lines, IEnumerable<string> view, string source)
		{
			foreach (string viewLine in view.Select(x => x.Trim()).Where(x => x.Length > 0 && !x.StartsWith(";", StringComparison.Ordinal)))
			{
				lines.Add(new SyncFilterLine(viewLine, source));
			}
		}

		public static FileReference GetSyncFilterFile(DirectoryReference rootDir)
		{
			return FileReference.Combine(UserSettings.GetConfigDir(rootDir), "p4sync.txt");
		}

		/// <summary>
		/// Writes the combined sync filter to .ugs/p4sync.txt, with a comment naming the setting that produced each group of lines.
		/// </summary>
		public static void SaveSyncFilterFile(DirectoryReference rootDir, IEnumerable<SyncFilterLine> lines, ILogger logger)
		{
			FileReference file = GetSyncFilterFile(rootDir);
			try
			{
				StringBuilder text = new StringBuilder();
				text.AppendLine("# Generated by UnrealGameSync from the sync filter for this workspace. Changes to this file are overwritten.");

				string? source = null;
				foreach (SyncFilterLine line in lines)
				{
					if (!String.Equals(line.Source, source, StringComparison.Ordinal))
					{
						source = line.Source;
						text.AppendLine();
						text.AppendLine($"# {source}");
					}
					text.AppendLine(line.Line);
				}

				string newText = text.ToString();
				if (FileReference.Exists(file) && String.Equals(FileReference.ReadAllText(file), newText, StringComparison.Ordinal))
				{
					return;
				}

				// Write to a temporary file and move it into place to ensure that external tools never read a partial filter.
				// The temporary file name is unique to avoid a race between concurrent saves from the GUI and the CLI.
				UserSettings.CreateConfigDir(file.Directory);
				FileReference tempFile = new FileReference($"{file.FullName}.{Guid.NewGuid():N}.tmp");
				try
				{
					FileReference.WriteAllText(tempFile, newText);
					FileReference.Move(tempFile, file, overwrite: true);
				}
				finally
				{
					FileReference.Delete(tempFile);
				}
			}
			catch (Exception ex)
			{
				logger.LogWarning(ex, "Unable to save sync filter to {File}: {Message}", file, ex.Message);
			}
		}

		static void EnableFilter(Guid uniqueId, HashSet<Guid> enabled, Dictionary<Guid, WorkspaceSyncCategory> uniqueIdToFilter)
		{
			if (enabled.Add(uniqueId))
			{
				WorkspaceSyncCategory? category;
				if (uniqueIdToFilter.TryGetValue(uniqueId, out category))
				{
					foreach (Guid requiresUniqueId in category.Requires)
					{
						EnableFilter(requiresUniqueId, enabled, uniqueIdToFilter);
					}
				}
			}
		}
	}
}
