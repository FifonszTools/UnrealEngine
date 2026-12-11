// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
using System;
using System.Collections.Generic;
using System.Linq;
using System.IO;
using AutomationTool;
using EpicGames.Localization;
using EpicGames.Core;
using Microsoft.Extensions.Logging;




[Help("Updates the external localization data using the arguments provided.")]
[Help("UEProjectRoot", "Optional root-path to the project we're gathering for (defaults to CmdEnv.LocalRoot if unset).")]
[Help("UEProjectDirectory", "Sub-path to the project we're gathering for (relative to UEProjectRoot).")]
[Help("UEProjectName", "Optional name of the project we're gathering for (should match its .uproject file, eg QAGame).")]
[Help("LocalizationProjectNames", "Comma separated list of the projects to gather text from.")]
[Help("LocalizationBranch", "Optional suffix to use when uploading the new data to the localization provider.")]
[Help("LocalizationProvider", "Optional localization provide override.")]
[Help("LocalizationSteps", "Optional comma separated list of localization steps to perform [Download, Gather, Import, Export, Compile, GenerateReports, Upload] (default is all). Only valid for projects using a modular config, unless -FilterMonolithicConfigSteps is also given. Names are not case-sensitive.")]
[Help("IncludePlugins", "Optional flag to include plugins from within the given UEProjectDirectory as part of the gather. This may optionally specify a comma separated list of the specific plugins to gather (otherwise all plugins will be gathered).")]
[Help("IncludePluginsDirectory", "Optional parameter that is a list of relative paths to a directory under UEProjectDirectory separated by a ';' character. All plugins under this directory will be gathered from (if not excluded) E.g -IncludePluginsDirectory=\"Plugins/A;Plugins/B;Plugins/C\"")]
[Help("ExcludePlugins", "Optional comma separated list of plugins to exclude from the gather.")]
[Help("ExcludePluginsDirectory", "Optional list of relative paths to a directory under UEProjectDirectory separated by the ';' character. All plugins under this directory will be excluded from gather. E.g -ExcludePluginsDirectory=\"Plugins/A;Plugins/B;Plugins/C\"")]
[Help("EnableIncludedPlugins", "Optional flag that passes all included plugins that aren't excluded to the -EnablePlugins editor argument to ensure content and metadata for plugins are loaded for gathering.")]
[Help("IncludePlatforms", "Optional flag to include platforms from within the given UEProjectDirectory as part of the gather.")]
[Help("AdditionalCommandletArguments", "Optional arguments to pass to the gather process.")]
[Help("FilterMonolithicConfigSteps", "Optional flag that forwards -LocalizationSteps to the gather commandlet so that a monolithic localization config runs only the requested steps. Off by default: a monolithic config has always run every step it declares regardless of -LocalizationSteps, and changing that changes what a run produces.")]
[Help("ImportOnlyChangedPO", "Optional flag to skip importing targets whose translations the localization provider reports as unchanged since we last took them. It assumes each run starts from the files revision control holds, as the managed workspaces of build machines do. Off by default: it changes what a run imports, and it needs both a provider that can answer the question and -WorkspaceRevision to record what each run downloads and imports. Without it, every translation is downloaded and imported.")]
[Help("ParallelGather", "Run the gather processes for a single batch in parallel rather than sequence.")]
[Help("DryRun", "Run the localization command without changing anything: every step runs, but what a step writes goes to a _dryrun file beside the real one (eg, Game_dryrun.archive), which later steps read in its place. Downloads are written the same way, nothing is uploaded to the localization vendor, and nothing is opened or submitted in revision control. The _dryrun files are deleted when the run starts and kept afterwards for inspection.")]
[Help("Preview", "Deprecated name for -DryRun.")]
[Help("DisableDryRunStartCleanup", "Optional flag that keeps the _dryrun files already there when a dry run starts, rather than deleting them.")]
[Help("EnableDryRunEndCleanup", "Optional flag that deletes the _dryrun files when a dry run ends. By default they are kept for inspection.")]
[Help("WorkspaceRevision", "Optional revision control revision that the whole workspace is synced to (eg, a Perforce changelist number). Only pass it when it's known for sure. The localization steps that record a gather revision next to their manifest record this one; without it, they clear the one they recorded.")]
[Help("IncrementalGather", "Optional flag to gather incrementally: each target only gathers again the files that changed since its gather revision (recorded next to its manifest), and keeps the rest of its manifest. A target is gathered in full when that isn't possible (eg, its gather revision or the workspace revision is unknown). It needs revision control (Perforce enabled), without which every target is gathered in full, and a workspace synced to the workspace revision without local changes, as only submitted changes are seen. A dry run only reads revision control, so it can gather incrementally too. This passes the -IncrementalGather flag along to all commandlets.")]
[Help("SkipLocalizationSync", "Optional flag to not sync the localization config and content folders to head at the start of the run: they are read as the workspace has them, eg on a build machine synced to the gathered revision, to run an earlier gather again at its own revision after newer localization data was submitted. Only allowed with -DryRun, as a real run submits over the files at head.")]
[Help("TemplateLocalizationConfigFiles", "An optional list of paths to localization config files to be used as templates for Auto localization config file generation. If the paths provided are relative, they should be relative to UEProjectDirectory. Else the path should be absolute. All paths should be separated by a ;.")]
[Help("SkipCI", "Optional flag that adds #skipci to the description of the submitted Perforce changelist, so that it does not trigger CI builds on its own.")]
[Help("EditorExe", "Optional editor executable to run the commandlets with, as an absolute path or a file name in Engine/Binaries/<Platform>. Defaults to the Development build of the project's editor target.")]
class Localize : BuildCommand
{
	public override void ExecuteBuild()
	{
		if (!LocalizeOperation.Execute(ParseOptions(), Logger))
		{
			Logger.LogError($"Errors detected in command line. Please fix the parameters and arguments for the command line and re-run the command..");
		}
	}

	/// <summary>Reads the options of the run from the command line.</summary>
	/// <returns>The options.</returns>
	private LocalizeOptions ParseOptions()
	{
		string UEProjectRoot = ParseParamValue("UEProjectRoot");
		string UEProjectDirectory = ParseParamValue("UEProjectDirectory");
		if (UEProjectDirectory == null)
		{
			throw new AutomationException("Missing required command line argument: 'UEProjectDirectory'");
		}

		string LocalizationProjectNames = ParseParamValue("LocalizationProjectNames");
		string LocalizationSteps = ParseParamValue("LocalizationSteps");
		bool bGatherPlugins = ParseParam("IncludePlugins");

		string AdditionalCommandletArguments = ParseParamValue("AdditionalCommandletArguments", Default: "");
		// We remove any leading or trailing quotes from AdditionalCommandletArguments
		if (!String.IsNullOrEmpty(AdditionalCommandletArguments))
		{
			AdditionalCommandletArguments = AdditionalCommandletArguments.Trim();
			if (AdditionalCommandletArguments.StartsWith("\"") && AdditionalCommandletArguments.EndsWith("\""))
			{
				// We subtract 2 to remove the last " character
				AdditionalCommandletArguments = AdditionalCommandletArguments[1..^1];
			}
		}

		if (ParseParam("Preview"))
		{
			Logger.LogWarning("-Preview is deprecated; use -DryRun instead.");
		}

		return new LocalizeOptions
		{
			// Quotes are dropped, as a profile quotes a path with spaces in it
			UEProjectRoot = String.IsNullOrEmpty(UEProjectRoot) ? null : new DirectoryReference(UEProjectRoot.Replace("\"", "")),
			UEProjectDirectory = UEProjectDirectory,
			UEProjectName = ParseParamValue("UEProjectName", Default: ""),
			LocalizationProjectNames = LocalizationProjectNames == null ? [] : LocalizationProjectNames.Split(','),
			LocalizationProviderName = ParseParamValue("LocalizationProvider", Default: ""),
			LocalizationBranch = ParseParamValue("LocalizationBranch"),
			UploadAllCultures = ParseParam("UploadAllCultures"),
			ProviderCommand = this,
			LocalizationSteps = LocalizationSteps?.Split(','),
			GatherPlugins = bGatherPlugins,
			IncludePlugins = bGatherPlugins ? SplitList(ParseParamValue("IncludePlugins"), ',') : [],
			IncludePluginsDirectories = SplitList(ParseParamValue("IncludePluginsDirectory"), ';'),
			ExcludePlugins = SplitList(ParseParamValue("ExcludePlugins"), ','),
			ExcludePluginsDirectories = SplitList(ParseParamValue("ExcludePluginsDirectory"), ';'),
			EnableIncludedPlugins = ParseParam("EnableIncludedPlugins"),
			IncludePlatforms = ParseParam("IncludePlatforms"),
			AdditionalCommandletArguments = AdditionalCommandletArguments,
			FilterMonolithicConfigSteps = ParseParam("FilterMonolithicConfigSteps"),
			ImportOnlyChangedPO = ParseParam("ImportOnlyChangedPO"),
			ParallelGather = ParseParam("ParallelGather"),
			DryRun = ParseParam("DryRun") || ParseParam("Preview"),
			DisableDryRunStartCleanup = ParseParam("DisableDryRunStartCleanup"),
			EnableDryRunEndCleanup = ParseParam("EnableDryRunEndCleanup"),
			WorkspaceRevision = ParseParamValue("WorkspaceRevision"),
			IncrementalGather = ParseParam("IncrementalGather"),
			SkipLocalizationSync = ParseParam("SkipLocalizationSync"),
			TemplateLocalizationConfigFiles = SplitList(ParseParamValue("TemplateLocalizationConfigFiles"), ';'),
			PreserveAutoGeneratedResources = ParseParam("PreserveAutoGeneratedResources"),
			ConsolidateConfigFiles = ParseParam("ConsolidateConfigFiles"),
			SkipCI = ParseParam("SkipCI"),
		};
	}

	/// <summary>Splits a list argument into its entries, as given.</summary>
	/// <param name="Value">The argument's value, such as "A,B". Null or empty for none.</param>
	/// <param name="Separator">The character between entries.</param>
	/// <returns>The entries, or none for no value.</returns>
	private static string[] SplitList(string Value, char Separator)
	{
		return String.IsNullOrEmpty(Value) ? [] : Value.Split(Separator);
	}
}

[Help("OnlyLoc", "Optional.  Only submit generated loc files, do not submit any other generated file.")]
[Help("NoRobomerge", "Optional.  Do not include the markup in the CL description to allow robomerging to other branches.")]
public class ExportMcpTemplates : BuildCommand
{
	public static string GetGameBackendFolder(FileReference ProjectFile)
	{
		return Path.Combine(ProjectFile.Directory.FullName, "Content", "Backend");
	}

	public static void RunExportTemplates(FileReference ProjectFile, bool bCheckoutAndSubmit, bool bOnlyLoc, bool bbNoRobomerge, string CommandletOverride)
	{
		string EditorExe = "UnrealEditor.exe";
		EditorExe = HostPlatform.Current.GetUnrealExePath(EditorExe);

		string GameBackendFolder = GetGameBackendFolder(ProjectFile);
		if (!DirectoryExists_NoExceptions(GameBackendFolder))
		{
			throw new AutomationException("Error: RunExportTemplates failure. GameBackendFolder not found. {0}", GameBackendFolder);
		}

		string FolderToGenerateIn = GameBackendFolder;

		string Parameters = "-GenerateLoc";

		int WorkingCL = -1;
		List<string> LoreOpenedFiles = null;
		string LoreChangeDescription = null;
		if (bCheckoutAndSubmit)
		{
			if (!CommandUtils.P4Enabled && !CommandUtils.LoreEnabled)
			{
				throw new AutomationException("Error: RunExportTemplates failure. bCheckoutAndSubmit used without access to P4 or Lore");
			}

			// Check whether all templates in folder are latest.  If not skip exporting.
			List<string> FilesPreviewSynced;
			if (CommandUtils.LoreEnabled)
			{
				// Lore previews the whole workspace sync, so keep only the files under the folder
				string FolderRepoPath = new DirectoryReference(FolderToGenerateIn).MakeRelativeTo(new DirectoryReference(CommandUtils.CmdEnv.LocalRoot)).Replace('\\', '/').TrimEnd('/') + "/";
				FilesPreviewSynced = Lore.Run("sync", "--dry-run").GetExcept<LoreSyncEntry>("complete").Select(x => x.Path).Where(x => x != null && x.StartsWith(FolderRepoPath, StringComparison.OrdinalIgnoreCase)).Distinct(StringComparer.OrdinalIgnoreCase).ToList();
			}
			else
			{
				CommandUtils.P4.PreviewSync(out FilesPreviewSynced, FolderToGenerateIn + "/...");
			}
			if (FilesPreviewSynced.Count() > 0)
			{
				Logger.LogInformation("Some files in folder {FolderToGenerateIn} are not latest, which means that these files might have already been updated by an earlier exporting job.  Skip this one.", FolderToGenerateIn);
				return;
			}

			String CLDescription = String.Format("RunExportTemplates Updated mcp templates using CL {0}", CurrentChangelist);
			if (bOnlyLoc)
			{
				CLDescription += " [OnlyLoc]";
			}
			if (!bbNoRobomerge)
			{
				CLDescription += "\r\n#robomerge[ALL] #DisregardExcludedAuthors";
			}

			if (CommandUtils.LoreEnabled)
			{
				// Lore has no checkout: remember the files the commandlet may change, to commit afterwards
				LoreOpenedFiles = CommandUtils.FindFiles("*", true, FolderToGenerateIn).ToList();
				LoreChangeDescription = CLDescription;
			}
			else
			{
				WorkingCL = CommandUtils.P4.CreateChange(CommandUtils.P4Env.Client, CLDescription);
				CommandUtils.P4.Edit(WorkingCL, FolderToGenerateIn + "/...");
			}
		}

		string Commandlet = string.IsNullOrWhiteSpace(CommandletOverride) ? "ExportTemplatesCommandlet" : CommandletOverride;
		CommandUtils.RunCommandlet(ProjectFile, EditorExe, Commandlet, Parameters);

		if (WorkingCL > 0)
		{
			CommandUtils.P4.RevertUnchanged(WorkingCL);

			if (bOnlyLoc)
			{
				// Revert all folders and files except GeneratedLoc.json
				foreach (string DirPath in Directory.GetDirectories(FolderToGenerateIn))
				{
					DirectoryInfo Dir = new DirectoryInfo(DirPath);
					CommandUtils.P4.Revert(WorkingCL, FolderToGenerateIn + "/" + Dir.Name + "/...");
				}

				foreach (string FilePath in Directory.GetFiles(FolderToGenerateIn))
				{
					FileInfo File = new FileInfo(FilePath);
					if (File.Name != "GeneratedLoc.json")
					{
						CommandUtils.P4.Revert(WorkingCL, FolderToGenerateIn + "/" + File.Name);
					}
				}
			}

			// If the CL is empty after the RevertUnchanged, the submit call will just delete the CL and return cleanly
			int SubmittedCL;
			CommandUtils.P4.Submit(WorkingCL, out SubmittedCL, false, true);
		}
		else if (LoreOpenedFiles != null)
		{
			// Same as above: only GeneratedLoc.json is kept with bOnlyLoc, and files that did not change are not committed
			FileReference GeneratedLocFile = FileReference.Combine(new DirectoryReference(FolderToGenerateIn), "GeneratedLoc.json");
			List<string> LoreFilesToCommit = LoreOpenedFiles;
			if (bOnlyLoc)
			{
				LoreFilesToCommit = LoreOpenedFiles.Where(x => new FileReference(x) == GeneratedLocFile).ToList();
				SourceControl.RevertFiles(LoreOpenedFiles.Where(x => new FileReference(x) != GeneratedLocFile).ToList());
			}
			SourceControl.CommitFiles(LoreFilesToCommit, LoreChangeDescription);
		}
	}

	public override void ExecuteBuild()
	{
		string ProjectName = ParseParamValue("ProjectName", null);
		if (string.IsNullOrWhiteSpace(ProjectName))
		{
			throw new AutomationException("Error: ExportMcpTemplates failure. No ProjectName defined!");
		}

		FileReference ProjectFile = new FileReference(CombinePaths(CmdEnv.LocalRoot, ProjectName, String.Format("{0}.uproject", ProjectName)));
		bool bOnlyLoc = ParseParam("OnlyLoc");
		bool bNoRobomerge = ParseParam("NoRobomerge");
		string CommandletOverride = ParseParamValue("Commandlet", null);
		RunExportTemplates(ProjectFile, true, bOnlyLoc, bNoRobomerge, CommandletOverride);
	}
}

// Legacy alias
class Localise : Localize
{
};
