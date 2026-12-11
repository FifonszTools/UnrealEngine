// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#nullable enable

using System.Collections.Generic;
using AutomationTool;
using EpicGames.Core;

namespace EpicGames.Localization;

/// <summary>
/// What a <see cref="LocalizeOperation"/> run gathers, and how. Each property matches an argument of the Localize command,
/// which documents it; list values are given as their separate entries rather than joined.
/// </summary>
public sealed class LocalizeOptions
{
	/// <summary>Root of the tree the project is in. Null uses the root of this workspace (CmdEnv.LocalRoot).</summary>
	public DirectoryReference? UEProjectRoot { get; init; }

	/// <summary>Path of the project to gather for, relative to <see cref="UEProjectRoot"/>, such as "Engine" or "FortniteGame".</summary>
	public required string UEProjectDirectory { get; init; }

	/// <summary>Name of the project's .uproject file, such as "QAGame". Empty when gathering for the engine.</summary>
	public string UEProjectName { get; init; } = "";

	/// <summary>Localization targets of the project to gather, such as "Engine" and "Editor".</summary>
	public IReadOnlyList<string> LocalizationProjectNames { get; init; } = [];

	/// <summary>Id of the localization provider to download from and upload to. Empty for none.</summary>
	public string LocalizationProviderName { get; init; } = "";

	/// <summary>Suffix the localization provider uploads under, such as a release branch name. Null for none.</summary>
	public string? LocalizationBranch { get; init; }

	/// <summary>Whether the localization provider uploads every culture rather than only the native one.</summary>
	public bool UploadAllCultures { get; init; }

	/// <summary>
	/// Command whose arguments the localization provider reads its own settings from, as providers created by the
	/// Localize command do. Null for none: the provider then takes <see cref="LocalizationBranch"/> and
	/// <see cref="UploadAllCultures"/> from here, and cannot read settings of its own. <see cref="DryRun"/> applies either way.
	/// </summary>
	public BuildCommand? ProviderCommand { get; init; }

	/// <summary>
	/// Localization steps to run, such as "Gather" (Download, Gather, Import, Export, Compile, GenerateReports, Upload),
	/// in any case. Null runs every step but GenerateReports.
	/// </summary>
	public IReadOnlyList<string>? LocalizationSteps { get; init; }

	/// <summary>Whether to gather the plugins under the project directory (-IncludePlugins).</summary>
	public bool GatherPlugins { get; init; }

	/// <summary>Plugins to gather when <see cref="GatherPlugins"/> is set, which may hold * or &amp; wildcards. Empty gathers every plugin.</summary>
	public IReadOnlyList<string> IncludePlugins { get; init; } = [];

	/// <summary>Directories relative to the project directory whose plugins are gathered too. Any entry turns on <see cref="GatherPlugins"/>.</summary>
	public IReadOnlyList<string> IncludePluginsDirectories { get; init; } = [];

	/// <summary>Plugins not to gather, which may hold * or &amp; wildcards. Only applies when plugins are gathered.</summary>
	public IReadOnlyList<string> ExcludePlugins { get; init; } = [];

	/// <summary>Directories relative to the project directory whose plugins are not gathered.</summary>
	public IReadOnlyList<string> ExcludePluginsDirectories { get; init; } = [];

	/// <summary>Whether the commandlets enable the gathered plugins (-EnablePlugins).</summary>
	public bool EnableIncludedPlugins { get; init; }

	/// <summary>Whether to gather the localization targets of the project's platform extensions.</summary>
	public bool IncludePlatforms { get; init; }

	/// <summary>Arguments added to every commandlet's command line, such as "-DisableSCCSubmit -GatherType=Source".</summary>
	public string AdditionalCommandletArguments { get; init; } = "";

	/// <summary>Whether a monolithic localization config runs only <see cref="LocalizationSteps"/>.</summary>
	public bool FilterMonolithicConfigSteps { get; init; }

	/// <summary>Whether to skip the import of targets whose translations the provider reports unchanged.</summary>
	public bool ImportOnlyChangedPO { get; init; }

	/// <summary>Whether the batches gather in parallel, each in its own editor.</summary>
	public bool ParallelGather { get; init; }

	/// <summary>Whether to run without changing anything: steps write _dryrun files, and nothing is uploaded or submitted.</summary>
	public bool DryRun { get; init; }

	/// <summary>Whether a dry run keeps the _dryrun files already there when it starts.</summary>
	public bool DisableDryRunStartCleanup { get; init; }

	/// <summary>Whether a dry run deletes its _dryrun files when it ends.</summary>
	public bool EnableDryRunEndCleanup { get; init; }

	/// <summary>Revision the whole workspace is synced to, such as a changelist number. Null when not known for sure.</summary>
	public string? WorkspaceRevision { get; init; }

	/// <summary>Whether each target gathers only the files that changed since its last gather.</summary>
	public bool IncrementalGather { get; init; }

	/// <summary>
	/// Whether the localization config and content folders are read as the workspace has them, rather than synced to head at
	/// the start of the run, eg on a build machine synced to the gathered revision. Only allowed with DryRun, as a real run submits
	/// over the files at head.
	/// </summary>
	public bool SkipLocalizationSync { get; init; }

	/// <summary>
	/// Localization config files to generate plugin configs from, absolute or relative to the project directory.
	/// Empty uses the default settings.
	/// </summary>
	public IReadOnlyList<string> TemplateLocalizationConfigFiles { get; init; } = [];

	/// <summary>Whether to keep the plugin localization configs generated for the run.</summary>
	public bool PreserveAutoGeneratedResources { get; init; }

	/// <summary>Whether every target gathers in a single editor.</summary>
	public bool ConsolidateConfigFiles { get; init; }

	/// <summary>
	/// Editor executable to run the commandlets with, as an absolute path or a file name in Engine/Binaries/&lt;Platform&gt;,
	/// such as "UnrealEditor-Cmd.exe". Null uses the running command's -EditorExe, else the Development build of the project's editor.
	/// </summary>
	public string? EditorExe { get; init; }

	/// <summary>Whether the submitted change carries #skipci.</summary>
	public bool SkipCI { get; init; }
}
