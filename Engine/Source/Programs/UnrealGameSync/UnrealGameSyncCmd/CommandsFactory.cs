// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using System.Runtime.InteropServices;

using UnrealGameSyncCmd.Commands;
using UnrealGameSyncCmd.Options;

namespace UnrealGameSyncCmd
{
	internal static class CommandsFactory
	{
		internal static CommandInfo[] GetCommands()
		{
			List<CommandInfo> commandInfos = PortableCommands();

			if (RuntimeInformation.IsOSPlatform(OSPlatform.Windows))
			{
				commandInfos.AddRange(GetWinCommand());
			}

			return commandInfos
				.OrderBy(x => x.Name, StringComparer.OrdinalIgnoreCase)
				.ToArray();
		}

		private static List<CommandInfo> PortableCommands()
		{
			return new List<CommandInfo>
			{
				new CommandInfo("init", typeof(InitCommand), typeof(InitCommandOptions),
				"ugs init [stream-path]",
				"Create a client for the given stream, or initializes an existing client for use by UGS.",
				maxPositionalArguments: 1
			),
				new CommandInfo("switch", typeof(SwitchCommand), typeof(SwitchCommandOptions),
				"ugs switch [project name|project path|stream]",
				"Changes the active project to the one in the workspace with the given name, or switches to a new stream.",
				maxPositionalArguments: 1
			),
				new CommandInfo("changes", typeof(ChangesCommand), typeof(ChangesCommandOptions),
				"ugs changes",
				"List recently submitted changes to the current branch."
			),
				new CommandInfo("badges", typeof(BadgesCommand), typeof(BadgesCommandOptions),
				"ugs badges [change]",
				"Shows CI badge status for recent changes, one change, or (with -Latest) the newest change whose badges pass. States come from the UGS metadata service; -Verify re-reads each badge from the Horde job it links to.",
				maxPositionalArguments: 1,
				getArgumentErrorExitCode: BadgesCommand.GetArgumentErrorExitCode
			),
				new CommandInfo("config", typeof(ConfigCommand), typeof(ConfigCommandOptions),
				"ugs config",
				"Updates the configuration for the current workspace."
			),
				new CommandInfo("filter", typeof(FilterCommand), typeof(FilterCommandOptions),
				"ugs filter",
				"View or edit workspace and global sync filters. Running without arguments still writes settings.json and p4sync.txt. Use ugs sync-plan for read-only JSON or ugs lore-view to generate a Lore view."
			),
				new CommandInfo("sync-plan", typeof(SyncPlanCommand), null,
				"ugs sync-plan -Json [-Binaries]",
				"Read-only. Run at the Perforce workspace root to print sync paths and ordered filters as JSON. Skips dynamic config scripts. -Binaries applies enabled archive filters. Use ugs filter to edit filters or ugs lore-view to generate a Lore view.",
				extraOptions: ["-Json", "-Binaries"]
			),
				new CommandInfo("sync", typeof(SyncCommand), typeof(SyncCommandOptions),
				"ugs sync [change|'latest']",
				"Syncs the current workspace to the given changelist, optionally removing all local state.",
				maxPositionalArguments: 1
			),
				new CommandInfo("backend", typeof(BackendCommand), typeof(BackendCommandOptions),
				"ugs backend [lore|perforce] [-Preview] [-Binaries] [-Remote=<url>] [-Branch=<name>] [-Store=<dir>] [-ReplaceLocalEdits]",
				"Shows or switches where the workspace's files come from: Perforce, or the Lore mirror. Switching to Lore lets Lore take over the files already synced (no re-download); -Preview says what that does without doing it.",
				maxPositionalArguments: 1
			),
				new CommandInfo("lore-check", typeof(LoreCheckCommand), typeof(LoreCheckCommandOptions),
				"ugs lore-check [-Repair]",
				"For a workspace in Lore mode: finds files Perforce changed outside UGS (eg. P4V's Get Latest, or reverting a file), which Perforce mode would put back at the workspace's changelist on its next sync. -Repair puts them back. Your changes (open or writable files) are left alone."
			),
				new CommandInfo("clean", typeof(CleanCommand), null,
				"ugs clean",
				"For a workspace in Lore mode that keeps Perforce in sync with Lore: rebuilds Perforce's have table from the files on disk (eg. after an interrupted sync). No file changes."
			),
				new CommandInfo("lore-index", typeof(LoreIndexCommand), typeof(LoreIndexCommandOptions),
				"ugs lore-index [-Remote=<url>] [-Branch=<name>] [-Store=<dir>] [-Rebuild] [-Extend=<change>] [-Lookup=<change>] [-Verify] [-Stream=<depot path>]",
				"Builds or refreshes the changelist-to-revision index for a Lore mirror branch, and optionally resolves a changelist or checks the index against Perforce."
			),
				new CommandInfo("lore-login", typeof(LoreLoginCommand), typeof(LoreLoginCommandOptions),
				"ugs lore-login [-Remote=<url>] [-CheckOnly]",
				"Checks access to a Lore repository, running the browser sign-in if there is no valid login."
			),
				new CommandInfo("lore-view", typeof(LoreViewCommand), typeof(LoreViewCommandOptions),
				"ugs lore-view",
				"Generate a Lore view from the workspace sync paths and filters. Use -Check to compare it with UGS for a list of paths. Use ugs filter to edit filters or ugs sync-plan for read-only JSON."
			),
				new CommandInfo("clients", typeof(ClientsCommand), typeof(ClientsCommandOptions),
				"ugs clients",
				"Lists all clients suitable for use on the current machine."
			),
				new CommandInfo("run", typeof(RunCommand), typeof(RunCommandOptions),
				"ugs run",
				"Runs the editor for the current branch. Other arguments are passed on to the editor.",
				forwardsUnknownArguments: true
			),
				new CommandInfo("build", typeof(BuildCommand), typeof(BuildCommandOptions),
				"ugs build [id]",
				"Runs the default build steps for the current project, or a particular step referenced by id.",
				maxPositionalArguments: 1
			),
				new CommandInfo("status", typeof(StatusCommand), null,
				"ugs status [-update]",
				"Shows the status of the currently synced branch.",
				extraOptions: ["-Update"]
			),
				new CommandInfo("login", typeof(LoginCommand), null,
				"ugs login",
				"Starts a interactive login flow against the configured Identity Provider",
				maxPositionalArguments: 1
			),
				new CommandInfo("version", typeof(VersionCommand), null,
				"ugs version",
				"Prints the current application version"
			),
				new CommandInfo("install", typeof(InstallCommand), null,
				null,
				null
			),
				new CommandInfo("uninstall", typeof(UninstallCommand), null,
				null,
				null
			),
				new CommandInfo("upgrade", typeof(UpgradeCommand), typeof(UpgradeCommandOptions),
				"ugs upgrade",
				"Upgrades the current installation with the latest build of UGS.",
				extraOptions: ["-TargetDir="]
			),
				new CommandInfo("settings", typeof(SettingsCommand), typeof(SettingsCommandOptions),
				"ugs settings",
				"Export the current ugs settings to a file"
			),
				new CommandInfo("crossbranchcache", typeof(CrossBranchCacheCommand), null,
				"ugs crossbranchcache",
				"Scans this workspace's already-synced files and records them in the cross-branch file cache, so sibling branch enlistments on this machine can reuse them instead of re-fetching from Perforce."
			),
			};
		}

		private static List<CommandInfo> GetWinCommand()
		{
			return new List<CommandInfo>()
			{
				new CommandInfo("tools", typeof(ToolsCommand), typeof(ToolsCommandCommandOptions),
				"ugs tools",
				"Install a Custom Tool. Only available for windows.",
				maxPositionalArguments: 1
				),
				new CommandInfo("archive", typeof(ArchiveCommand), typeof(ArchiveCommandOptions),
				"ugs archive",
				"Execute a command related to archives.",
				maxPositionalArguments: 1
				),
				new CommandInfo("archive-override", typeof(ArchiveOverrideCommand), typeof(ArchiveOverrideCommandOptions),
					"ugs archive-override",
					"Execute a command related to archives overrides per project.",
				maxPositionalArguments: 1
				),
			};
		}
	}
}
