// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading;
using System.Threading.Tasks;
using EpicGames.Core;
using EpicGames.Perforce;
using Microsoft.Extensions.Logging;
using UnrealGameSync;
using UnrealGameSync.Lore;
using UnrealGameSyncCmd.Utils;

namespace UnrealGameSyncCmd.Commands
{
	// These names form the JSON contract documented in README.md. Keep filter order intact.
	internal sealed record SyncPlan(
		string? ServerAndPort, string? UserName, string ClientName, string? StreamName,
		string Root, string BranchPath, string ProjectPath, bool Binaries, bool SkippedConfigScripts,
		IReadOnlyList<string> RelativeSyncPaths, IReadOnlyList<string> SyncFilter,
		IReadOnlyList<string> TransferExclusions,
		IReadOnlyList<Guid> UnresolvedWorkspaceCategories, IReadOnlyList<Guid> UnresolvedGlobalCategories)
	{
		public int Version { get; } = 1;
	}

	// Normal CommandContext initialization can repair state, save presets and execute project scripts.
	internal sealed class SyncPlanCommand : ICommand
	{
		public static async Task ExecuteAsync(CommandLineArguments args, DirectoryReference root, UserSettings globals, ILogger logger,
			TextWriter output, Func<UserWorkspaceSettings, Task<(ProjectInfo, ConfigFile)>> readProject)
		{
			if (!args.HasOption("-Json"))
			{
				throw new UserErrorException("Use ugs sync-plan -Json [-Binaries].");
			}
			bool requestBinaries = args.HasOption("-Binaries");
			args.CheckAllArgumentsUsed();
			if (globals.GlobalSettingsReadFailed || globals.Global.Filter == null)
			{
				throw new UserErrorException("Cannot plan a sync with unreadable UGS global settings.");
			}
			if (!UserWorkspaceSettings.TryLoad(root, out UserWorkspaceSettings? workspace, persistRecovery: false)
				|| workspace.Backend != WorkspaceBackend.Perforce || String.IsNullOrWhiteSpace(workspace.ClientName)
				|| String.IsNullOrWhiteSpace(workspace.ProjectPath) || workspace.Filter == null)
			{
				throw new UserErrorException("Run sync-plan from the root of an initialized Perforce workspace.");
			}
			if (!String.IsNullOrEmpty(workspace.BranchPath))
			{
				throw new UserErrorException("sync-plan requires a branch mapped at the Perforce client root.");
			}

			(ProjectInfo project, ConfigFile config) = await readProject(workspace);
			UserProjectSettings settings = globals.ReadProjectSettings(project, workspace);
			if (String.IsNullOrWhiteSpace(settings.Version))
			{
				settings.Preset = workspace.Preset;
			}
			settings.Preset = CommandContext.GetProjectPreset(config, project.ProjectIdentifier, settings) ?? settings.Preset;

			bool skippedScripts = config.GetValues("IniDynamicInjection.Inject", Array.Empty<string>(), project.ProjectIdentifier).Length > 0;
			if (skippedScripts)
			{
				logger.LogWarning("The read-only sync plan omits dynamic config injection scripts.");
			}
			bool binaries = requestBinaries && !settings.ArchivesDeactivated;
			WorkspaceSyncInputs inputs = WorkspaceSyncInputs.Create(project, workspace, settings, globals, config, binaries);

			// Global settings can also contain categories from other projects. Keep the two scopes separate.
			Dictionary<Guid, WorkspaceSyncCategory> categories = ConfigUtils.GetSyncCategories(config);
			Guid[] Unresolved(FilterSettings filter) => filter.GetCategories().Keys.Where(id => !categories.ContainsKey(id)).OrderBy(id => id).ToArray();

			SyncPlan plan = new SyncPlan(workspace.ServerAndPort, workspace.UserName, project.ClientName, project.StreamName,
				project.LocalRootPath.FullName, project.BranchPath, project.ProjectPath, binaries, skippedScripts,
				inputs.RelativeSyncPaths, inputs.SyncFilter, [WorkspaceUpdate.BuildVersionFileName],
				Unresolved(workspace.Filter), Unresolved(globals.Global.Filter));
			await output.WriteLineAsync(JsonSerializer.Serialize(plan));
		}

		internal static FileReference GetLocalProjectPath(UserWorkspaceSettings workspace, IReadOnlyList<string> paths)
		{
			// Consumers resolve client-relative sync paths against Root. A nested client root would target different files.
			if (paths.Count != 1)
			{
				throw new UserErrorException($"Expected a single mapping for {workspace.ClientProjectPath}.");
			}
			FileReference project = new FileReference(paths[0]);
			string relativePath = "/" + project.MakeRelativeTo(workspace.RootDir).Replace(Path.DirectorySeparatorChar, '/');
			StringComparison comparison = OperatingSystem.IsWindows() ? StringComparison.OrdinalIgnoreCase : StringComparison.Ordinal;
			if (!project.IsUnderDirectory(workspace.RootDir) || !String.Equals(relativePath, workspace.ProjectPath, comparison))
			{
				throw new UserErrorException($"Expected {workspace.ClientProjectPath} at {workspace.ProjectPath} relative to {workspace.RootDir}, but Perforce mapped it to {project}.");
			}
			return project;
		}

		public static async Task<(ProjectInfo, ConfigFile)> ReadProjectAsync(UserWorkspaceSettings workspace, ILoggerFactory loggerFactory, ILogger logger, CancellationToken cancellationToken)
		{
			using IPerforceConnection perforce = await PerforceConnectionUtils.ConnectAsync(workspace, loggerFactory);
			List<string> paths = await perforce.WhereAsync(workspace.ClientProjectPath, cancellationToken).Where(x => !x.Unmap).Select(x => x.Path).ToListAsync(cancellationToken);
			FileReference localProject = GetLocalProjectPath(workspace, paths);
			workspace.LocalProjectPath = localProject;
			// Match WorkspaceStateUtils.ReadWorkspaceState without creating or updating state.json.
			ProjectInfo project;
			if (WorkspaceState.TryLoad(workspace.RootDir, out WorkspaceState? state)
				&& state.SettingsTimeUtc == workspace.LastModifiedTimeUtc
				&& String.Equals(state.StreamName, await perforce.GetCurrentStreamAsync(cancellationToken), StringComparison.OrdinalIgnoreCase))
			{
				if (!String.Equals(state.ClientName, workspace.ClientName, StringComparison.OrdinalIgnoreCase)
					|| state.BranchPath != workspace.BranchPath || state.ProjectPath != workspace.ProjectPath)
				{
					throw new UserErrorException("Cached project does not match the current workspace settings.");
				}
				project = new ProjectInfo(workspace.RootDir, state.ClientName, state.BranchPath, state.ProjectPath,
					localProject.FullName, state.StreamName, state.ProjectIdentifier, state.IsEnterpriseProject);
			}
			else
			{
				project = await ProjectInfo.CreateAsync(perforce, workspace, cancellationToken);
			}
			ConfigFile config = await ConfigUtils.ReadStaticProjectConfigAsync(perforce, project, logger, cancellationToken);
			return (project, config);
		}
	}
}
