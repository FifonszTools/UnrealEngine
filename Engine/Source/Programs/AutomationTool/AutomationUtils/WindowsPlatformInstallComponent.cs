// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using AutomationTool;
using AutomationUtils.Automation;
using EpicGames.Core;
using Microsoft.Extensions.Logging;
using UnrealBuildTool;

namespace AutomationUtils;

/// Groups install bundles and their subsets into a unit installed one way: as part of the required base install, as an optional
/// selective download option in the base install, or as a modular DLC with its own artifact. Bundles that none of these should install
/// are claimed by ignored components instead. Defined in the install bundle config as [WindowsPlatformInstallComponent Name] sections
/// and only created through LoadComponentsFromConfig.
public class WindowsPlatformInstallComponent
{
	/// How the content of a component is installed
	public enum ComponentType
	{
		/// Required content in the base artifact. Exactly one is required, and it may not depend on other components.
		BaseInstall,
		/// Opt in selective download content in the base artifact. May not depend on modular DLC.
		BaseInstallOptional,
		/// Content split into its own artifact. Must depend on the base install if it has content, and may not depend on optional base install content.
		ModularDLC,
		/// Content in the base artifact that is never part of a selective download option or modular DLC, e.g. content the launcher installs
		/// separately or that is never installed. Skipped by selective download and modular DLC generation, and no other component may depend on it.
		Ignored,
	}

	// Config section prefix for component definitions, followed by the component name
	private const string InstallComponentSectionPrefix = "WindowsPlatformInstallComponent ";
	// Written by the chunk assigner to the generated install bundle config, see ChunkAssignerShared.WriteGeneratedInstallBundleIni
	private const string GeneratedInstallBundleSettingsSection = "GeneratedInstallBundleSettings";

	// Appended to errors caused by how bundles are assigned to components or depend on each other
	private const string BundleListHint = "Double check the bundle dependency chain and the WindowsPlatformInstallComponent bundle lists";
	// Bundle dependencies listed for each component dependency in dependency errors, the rest are only counted. Generated bundles can add many.
	private const int MaxListedBundleDependenciesPerLink = 10;

	/// Unique name from the config section. Also the cloud app alias of this component: the base install name is the base app in
	/// dependency trees, and each non-empty modular DLC name is the cloud app of its artifact.
	public string Name { get; private set; }

	/// How this component's content is installed
	public ComponentType Type { get; private set; }

	/// Stable 32 character hex guid for this component in selective download configs. Only set for base install types.
	public string SelectiveDownloadComponentId { get; private set; }

	/// Other selective download option IDs that also request this component's tags, e.g. hidden options that duplicate it to stand in for
	/// option dependencies, which EGL doesn't support. Only set for optional base install components.
	public IReadOnlyList<string> AdditionalSelectiveDownloadComponentIds { get; private set; }

	/// Chunk assigner a build must use for this component to exist. Builds made with another one skip the component. Never set for the base install.
	public string RequiredChunkAssigner { get; private set; }

	/// Chunk assigners whose builds skip this component. Never set for the base install.
	public IReadOnlyList<string> ExcludedChunkAssigners { get; private set; }

	/// Direct and indirect component dependencies, derived from the bundle dependencies
	public IReadOnlySet<string> Dependencies => DependencySet;

	// Order in which components claim bundles through BundleRegex, lowest first. Defaults to int.MaxValue. Components may share a priority
	// as long as their regexes don't claim the same bundle.
	private int Priority;
	// Bundle names explicitly claimed in config, these win regardless of priority
	private IReadOnlySet<string> BundleNames;
	// Case insensitive regexes from config that claim bundles whose whole name matches
	private IReadOnlyList<Regex> BundleRegex;
	// Resolved while loading
	private readonly Dictionary<string, BundleUtils.BundleSettings> Bundles;
	private readonly Dictionary<string, BundleUtils.BundleSubsetSettings> BundleSubsets;
	private readonly HashSet<string> DependencySet;
	// Direct dependency component -> Bundle dependencies that cause it ("Bundle -> DependencyBundle"), kept for error reporting
	private readonly Dictionary<string, HashSet<string>> DirectDependencyBundles;

	// Components can only be created by loading them from config
	private WindowsPlatformInstallComponent()
	{
		Bundles = new(StringComparer.OrdinalIgnoreCase);
		BundleSubsets = new(StringComparer.OrdinalIgnoreCase);
		DependencySet = new(StringComparer.OrdinalIgnoreCase);
		DirectDependencyBundles = new(StringComparer.OrdinalIgnoreCase);
		AdditionalSelectiveDownloadComponentIds = [];
		ExcludedChunkAssigners = [];
	}

	/// True if this is the required base install component
	public bool IsBaseInstall => Type == ComponentType.BaseInstall;

	/// True if this is an optional selective download component in the base install
	public bool IsBaseInstallOptional => Type == ComponentType.BaseInstallOptional;

	/// True if this component is split into its own modular DLC artifact
	public bool IsModularDLC => Type == ComponentType.ModularDLC;

	private bool IsIgnored => Type == ComponentType.Ignored;

	/// True if this component owns no bundles that can match files, so it has no content. Empty modular DLC get no artifact, and
	/// non-empty ones are still skipped at chunk time if no staged files end up in them.
	public bool IsEmpty => !Bundles.Values.Any(CanContainFiles);

	/// True if this component's tag lists include the empty tag for untagged files. Optional base content is only installed
	/// on top of the base install and ignored content is never installed with it, so untagged files always come from the base install or a modular DLC.
	public bool IncludesUntaggedFiles => IsBaseInstall || IsModularDLC;

	/// True if builds made with the given chunk assigner have this component, see RequiredChunkAssigner and ExcludedChunkAssigners
	public bool ExistsInBuild(string BuildChunkAssigner)
	{
		if (!string.IsNullOrEmpty(RequiredChunkAssigner) && !string.Equals(RequiredChunkAssigner, BuildChunkAssigner, StringComparison.OrdinalIgnoreCase))
		{
			return false;
		}
		return !ExcludedChunkAssigners.Contains(BuildChunkAssigner, StringComparer.OrdinalIgnoreCase);
	}

	/// Every tag this component's files could have, plus the empty tag when IncludesUntaggedFiles is set. Not every tag has staged files.
	public HashSet<string> GetAllTags()
	{
		HashSet<string> Tags = [.. Bundles.SelectMany(Bundle => Bundle.Value.Tags.Concat(Bundle.Value.VirtualBundleParents))];
		Tags.UnionWith(BundleSubsets.SelectMany(Subset => Subset.Value.Tags));
		if (IncludesUntaggedFiles)
		{
			Tags.Add("");
		}
		return Tags;
	}

	/// <summary>
	/// Gets the bundles assigned to non-empty modular DLC components. The component name is also the cloud app of its artifact.
	/// Bundles without an assignment go into the base artifact.
	/// </summary>
	/// <param name="Components">Components to get assignments from, keyed by component name</param>
	/// <returns>Bundle name to the name of the non-empty modular DLC component it is assigned to</returns>
	public static IReadOnlyDictionary<string, string> GetModularBundleComponentAssignments(IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components)
	{
		Dictionary<string, string> BundleToComponent = new(StringComparer.OrdinalIgnoreCase);
		foreach (WindowsPlatformInstallComponent Component in Components.Values.Where(Component => Component.IsModularDLC && !Component.IsEmpty))
		{
			foreach (string BundleName in Component.Bundles.Keys)
			{
				BundleToComponent.Add(BundleName, Component.Name);
			}
		}
		return BundleToComponent;
	}

	/// <summary>
	/// Gets the chunk assigner that produced the build's bundles from the stamp it writes to the generated install bundle config, see
	/// ChunkAssignerShared.WriteGeneratedInstallBundleIni. Components and the selective download template are chosen by it.
	/// </summary>
	/// <param name="BundleConfig">Install bundle config hierarchy, including the generated install bundle config</param>
	/// <returns>The chunk assigner name, or an empty string for chunk assigners that don't write the stamp</returns>
	public static string GetBuildChunkAssigner(ConfigHierarchy BundleConfig)
	{
		return BundleConfig.GetString(GeneratedInstallBundleSettingsSection, "ChunkAssigner", out string BuildChunkAssigner) ? BuildChunkAssigner.Trim() : "";
	}

	/// <summary>
	/// Loads the bundles, bundle subsets, and install components from config.
	/// </summary>
	/// <param name="ProjectDir">Project directory to load the Win64 install bundle config from</param>
	/// <param name="CustomConfig">Custom config to layer on top, e.g. MSGameStore. May be null.</param>
	/// <param name="Components">Loaded components keyed by component name</param>
	public static void LoadComponentsFromConfig(DirectoryReference ProjectDir, string CustomConfig, out IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components)
	{
		ConfigHierarchy BundleConfig = BundleUtils.LoadConfigHierarchy(ProjectDir, UnrealTargetPlatform.Win64, CustomConfig);
		BundleUtils.LoadBundleConfig(BundleConfig, out IReadOnlyDictionary<string, BundleUtils.BundleSettings> Bundles);
		BundleUtils.LoadBundleSubsetConfig(BundleConfig, out IReadOnlyDictionary<string, BundleUtils.BundleSubsetSettings> BundleSubsets);
		LoadComponentsFromConfig(BundleConfig, Bundles, BundleSubsets, out Components);
	}

	/// <summary>
	/// Loads the install components from config, assigns every bundle and its subsets to exactly one component, and computes
	/// the component dependencies. Throws if the config is invalid, a bundle has no component, or the dependencies break the
	/// rules for a component type or form a cycle.
	/// </summary>
	/// <param name="BundleConfig">Install bundle config hierarchy containing the component sections</param>
	/// <param name="Bundles">Loaded bundles, sorted by bundle Order</param>
	/// <param name="BundleSubsets">Loaded bundle subsets</param>
	/// <param name="Components">Loaded components keyed by component name</param>
	public static void LoadComponentsFromConfig(ConfigHierarchy BundleConfig,
		IReadOnlyDictionary<string, BundleUtils.BundleSettings> Bundles,
		IReadOnlyDictionary<string, BundleUtils.BundleSubsetSettings> BundleSubsets,
		out IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components)
	{
		Dictionary<string, WindowsPlatformInstallComponent> ComponentsLookup = new(StringComparer.OrdinalIgnoreCase);
		List<WindowsPlatformInstallComponent> SkippedComponents = [];
		string BuildChunkAssigner = GetBuildChunkAssigner(BundleConfig);
		// Sections merge case insensitively across config layers, but SectionNames lists each casing separately
		foreach (string SectionName in BundleConfig.SectionNames.Distinct(StringComparer.OrdinalIgnoreCase))
		{
			if (!SectionName.StartsWith(InstallComponentSectionPrefix, StringComparison.OrdinalIgnoreCase))
			{
				continue;
			}
			string Name = SectionName.Substring(InstallComponentSectionPrefix.Length);
			if (string.IsNullOrWhiteSpace(Name))
			{
				throw new AutomationException($"Invalid Windows install component section '{SectionName}', expected form is [{InstallComponentSectionPrefix}ComponentName]");
			}
			if (ComponentsLookup.ContainsKey(Name))
			{
				throw new AutomationException($"There is already a registered Windows install component under the name '{Name}'.");
			}
			WindowsPlatformInstallComponent Component = LoadComponent(BundleConfig, SectionName, Name);
			if (!Component.ExistsInBuild(BuildChunkAssigner))
			{
				// Its bundles go to the other components as if the section didn't exist, the runtime skips it the same way
				Log.Logger.LogInformation("Skipping install component {Component}, builds made with chunk assigner '{BuildChunkAssigner}' don't have it (RequiredChunkAssigner '{RequiredChunkAssigner}', ExcludedChunkAssigners '{ExcludedChunkAssigners}')",
					Name, BuildChunkAssigner, Component.RequiredChunkAssigner ?? "", string.Join(", ", Component.ExcludedChunkAssigners));
				SkippedComponents.Add(Component);
				continue;
			}
			ComponentsLookup.Add(Name, Component);
		}

		ValidateSkippedComponentOptions(ComponentsLookup, SkippedComponents, BuildChunkAssigner);
		ValidateComponents(ComponentsLookup);

		// Config section order is not stable, so fall back to the component name when priorities are equal. Ordinal to match the order the runtime uses.
		List<WindowsPlatformInstallComponent> SortedComponents =
		[
			.. ComponentsLookup.Values
				.OrderBy(Component => Component.Priority)
				.ThenBy(Component => Component.Name, StringComparer.Ordinal),
		];
		AssignBundles(SortedComponents, Bundles, BundleSubsets, out IReadOnlyDictionary<string, WindowsPlatformInstallComponent> BundleReverseLookup);
		ComputeDependencies(ComponentsLookup, Bundles, BundleReverseLookup);
		ValidateDependencies(ComponentsLookup);
		ValidateTags(SortedComponents);

		foreach (WindowsPlatformInstallComponent Component in SortedComponents)
		{
			// Subsets only come with their owning bundle, so a component without file matching bundles has no content at all
			if (Component.IsEmpty)
			{
				Log.Logger.LogWarning("Install component {Component} did not match any bundles that can contain files", Component.Name);
			}
		}

		Components = ComponentsLookup;
	}

	private static bool CanContainFiles(BundleUtils.BundleSettings Bundle)
	{
		return Bundle.FileRegex.Count > 0 || Bundle.Files.Count > 0;
	}

	private static WindowsPlatformInstallComponent LoadComponent(ConfigHierarchy BundleConfig, string SectionName, string Name)
	{
		WindowsPlatformInstallComponent Component = new();
		Component.Name = Name;
		// TryParse also accepts numeric values and comma separated combinations, so require the parsed name to match the config value exactly
		if (!BundleConfig.GetString(SectionName, "Type", out string ComponentTypeStr) ||
		    !Enum.TryParse(ComponentTypeStr, true, out ComponentType Type) ||
		    !string.Equals(Enum.GetName(Type), ComponentTypeStr.Trim(), StringComparison.OrdinalIgnoreCase))
		{
			throw new AutomationException($"Install component {Name} has a missing or invalid Type '{ComponentTypeStr}'. Type must be exactly one of: {string.Join(", ", Enum.GetNames<ComponentType>())}");
		}
		Component.Type = Type;
		// GetInt32 also returns false when the value doesn't parse, so check the key exists first to catch malformed values
		Component.Priority = int.MaxValue;
		if (BundleConfig.GetString(SectionName, "Priority", out string PriorityText))
		{
			if (!BundleConfig.GetInt32(SectionName, "Priority", out int Priority))
			{
				throw new AutomationException($"Install component {Name} has an invalid Priority '{PriorityText}'. The Priority should be an integer");
			}
			Component.Priority = Priority;
		}

		bool bHasSelectiveDownloadId = BundleConfig.GetString(SectionName, "SelectiveDownloadComponentId", out string SdComponentId);
		List<string> AdditionalSdComponentIds = GetArrayOrEmpty(BundleConfig, SectionName, "AdditionalSelectiveDownloadComponentIds");
		if (Component.IsBaseInstall || Component.IsBaseInstallOptional)
		{
			if (!bHasSelectiveDownloadId)
			{
				throw new AutomationException($"Install component {Name} is missing a SelectiveDownloadComponentId. Base install types must provide one for their selective download option");
			}
			ValidateSelectiveDownloadId(Name, "SelectiveDownloadComponentId", SdComponentId);
			Component.SelectiveDownloadComponentId = SdComponentId;
			foreach (string AdditionalSdComponentId in AdditionalSdComponentIds)
			{
				ValidateSelectiveDownloadId(Name, "AdditionalSelectiveDownloadComponentIds", AdditionalSdComponentId);
				if (string.Equals(AdditionalSdComponentId, SdComponentId, StringComparison.OrdinalIgnoreCase))
				{
					throw new AutomationException($"Install component {Name} lists its own SelectiveDownloadComponentId {SdComponentId} in AdditionalSelectiveDownloadComponentIds");
				}
			}
			Component.AdditionalSelectiveDownloadComponentIds = [.. AdditionalSdComponentIds.Distinct(StringComparer.OrdinalIgnoreCase)];
		}
		else if (bHasSelectiveDownloadId || AdditionalSdComponentIds.Count > 0)
		{
			throw new AutomationException($"Install component {Name} is {Type} but has selective download component IDs. Only base install types are part of the base game selective download config");
		}

		if (BundleConfig.GetString(SectionName, "RequiredChunkAssigner", out string RequiredChunkAssigner) && !string.IsNullOrWhiteSpace(RequiredChunkAssigner))
		{
			Component.RequiredChunkAssigner = RequiredChunkAssigner;
		}
		List<string> ExcludedChunkAssigners = GetArrayOrEmpty(BundleConfig, SectionName, "ExcludedChunkAssigners");
		if (ExcludedChunkAssigners.Any(string.IsNullOrWhiteSpace))
		{
			// The runtime reads the same config and compares each entry to the build's chunk assigner, which is empty for unstamped builds
			throw new AutomationException($"Install component {Name} has a blank ExcludedChunkAssigners entry. Every entry must name a chunk assigner");
		}
		Component.ExcludedChunkAssigners = [.. ExcludedChunkAssigners.Distinct(StringComparer.OrdinalIgnoreCase)];
		if (Component.RequiredChunkAssigner != null || Component.ExcludedChunkAssigners.Count > 0)
		{
			// The base install is in every build. Other components come and go between builds, optional base content together with a selective
			// download template that leaves out its option.
			if (Component.IsBaseInstall)
			{
				throw new AutomationException($"Install component {Name} is the base install but has a RequiredChunkAssigner or ExcludedChunkAssigners. The base install is part of every build");
			}
			if (Component.RequiredChunkAssigner != null && Component.ExcludedChunkAssigners.Contains(Component.RequiredChunkAssigner, StringComparer.OrdinalIgnoreCase))
			{
				throw new AutomationException($"Install component {Name} lists its RequiredChunkAssigner {Component.RequiredChunkAssigner} in ExcludedChunkAssigners, so no build would have it");
			}
		}

		Component.BundleNames = GetArrayOrEmpty(BundleConfig, SectionName, "BundleNames").ToHashSet(StringComparer.OrdinalIgnoreCase);
		Component.BundleRegex = CompileRegexes(Name, GetArrayOrEmpty(BundleConfig, SectionName, "BundleRegex"));
		if (Component.BundleNames.Count == 0 && Component.BundleRegex.Count == 0)
		{
			throw new AutomationException($"Install component {Name} must specify at least one of BundleNames or BundleRegex");
		}
		return Component;
	}

	private static List<string> GetArrayOrEmpty(ConfigHierarchy BundleConfig, string SectionName, string Key)
	{
		return BundleConfig.GetArray(SectionName, Key, out List<string> Values) ? Values : [];
	}

	private static void ValidateSelectiveDownloadId(string ComponentName, string Key, string Id)
	{
		if (!Guid.TryParseExact(Id, "N", out Guid _))
		{
			throw new AutomationException($"Install component {ComponentName} has an invalid {Key} value '{Id}'. The ID should be a 32 character hex guid");
		}
	}

	private static List<Regex> CompileRegexes(string ComponentName, List<string> Patterns)
	{
		List<Regex> Result = [];
		foreach (string Pattern in Patterns)
		{
			try
			{
				// Anchor so a pattern must match the whole name, e.g. GFP_JunoRoot doesn't also claim GFP_JunoRootOptional
				Result.Add(new Regex($"^(?:{Pattern})$", RegexOptions.IgnoreCase));
			}
			catch (ArgumentException Ex)
			{
				throw new AutomationException($"Install component {ComponentName} has an invalid regex '{Pattern}': {Ex.Message}");
			}
		}
		return Result;
	}

	/// <summary>
	/// Records that a value belongs to a component, for values that may only belong to one component.
	/// </summary>
	/// <param name="ValueToComponent">Owning component name keyed by value</param>
	/// <param name="Value">Value being claimed</param>
	/// <param name="ComponentName">Component claiming the value</param>
	/// <param name="GetConflictMessage">Builds the error for a value that already belongs to the given other component</param>
	/// <returns>False if the component already owned the value</returns>
	private static bool ClaimUniqueValue(Dictionary<string, string> ValueToComponent, string Value, string ComponentName, Func<string, string> GetConflictMessage)
	{
		if (ValueToComponent.TryGetValue(Value, out string ExistingComponent))
		{
			if (!ExistingComponent.Equals(ComponentName, StringComparison.OrdinalIgnoreCase))
			{
				throw new AutomationException(GetConflictMessage(ExistingComponent));
			}
			return false;
		}
		ValueToComponent.Add(Value, ComponentName);
		return true;
	}

	private static void ValidateSkippedComponentOptions(IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components, IReadOnlyList<WindowsPlatformInstallComponent> SkippedComponents, string BuildChunkAssigner)
	{
		// A skipped component's selective download option is left out of this build's template, so a component that still adds its tags to that
		// option would fail the config generation with a less obvious missing option error
		foreach (WindowsPlatformInstallComponent Component in Components.Values.OrderBy(Component => Component.Name, StringComparer.OrdinalIgnoreCase))
		{
			foreach (WindowsPlatformInstallComponent SkippedComponent in SkippedComponents)
			{
				if (!string.IsNullOrEmpty(SkippedComponent.SelectiveDownloadComponentId) && Component.AdditionalSelectiveDownloadComponentIds.Contains(SkippedComponent.SelectiveDownloadComponentId, StringComparer.OrdinalIgnoreCase))
				{
					throw new AutomationException($"Install component {Component.Name} adds its tags to the selective download option {SkippedComponent.SelectiveDownloadComponentId} of {SkippedComponent.Name}, " +
						$"which builds made with chunk assigner '{BuildChunkAssigner}' don't have. Limit {Component.Name} to the same builds as {SkippedComponent.Name} or remove the ID from its AdditionalSelectiveDownloadComponentIds");
				}
			}
		}
	}

	private static void ValidateComponents(IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components)
	{
		List<WindowsPlatformInstallComponent> BaseComponents = [.. Components.Values.Where(Component => Component.IsBaseInstall).OrderBy(Component => Component.Name, StringComparer.OrdinalIgnoreCase)];
		if (BaseComponents.Count != 1)
		{
			throw new AutomationException(BaseComponents.Count == 0
				? "A base install component is required but none were found"
				: $"Multiple base install components found: {string.Join(", ", BaseComponents.Select(Component => Component.Name))}");
		}

		// The base install option is always installed, so adding tags to or from it would make optional content required
		WindowsPlatformInstallComponent BaseComponent = BaseComponents[0];
		if (BaseComponent.AdditionalSelectiveDownloadComponentIds.Count > 0)
		{
			throw new AutomationException($"Base install component {BaseComponent.Name} has AdditionalSelectiveDownloadComponentIds, but its content is always installed so it can't add its tags to other options");
		}
		List<string> ComponentsAddingToBase =
		[
			.. Components.Values
				.Where(Component => Component.AdditionalSelectiveDownloadComponentIds.Contains(BaseComponent.SelectiveDownloadComponentId, StringComparer.OrdinalIgnoreCase))
				.Select(Component => Component.Name).Order(StringComparer.OrdinalIgnoreCase),
		];
		if (ComponentsAddingToBase.Count > 0)
		{
			throw new AutomationException($"Install components {string.Join(", ", ComponentsAddingToBase)} list the base install SelectiveDownloadComponentId {BaseComponent.SelectiveDownloadComponentId} in AdditionalSelectiveDownloadComponentIds, which would make their optional content required");
		}

		Dictionary<string, string> SelectiveDownloadIdToComponent = new(StringComparer.OrdinalIgnoreCase);
		Dictionary<string, string> BundleNameToComponent = new(StringComparer.OrdinalIgnoreCase);
		foreach (WindowsPlatformInstallComponent Component in Components.Values)
		{
			if (!string.IsNullOrEmpty(Component.SelectiveDownloadComponentId))
			{
				ClaimUniqueValue(SelectiveDownloadIdToComponent, Component.SelectiveDownloadComponentId, Component.Name,
					ExistingComponent => $"SelectiveDownloadComponentId {Component.SelectiveDownloadComponentId} is used by both {ExistingComponent} and {Component.Name}, the value must be unique");
			}

			foreach (string BundleName in Component.BundleNames)
			{
				ClaimUniqueValue(BundleNameToComponent, BundleName, Component.Name,
					ExistingComponent => $"Bundle {BundleName} cannot be explicitly assigned to more than one install component but is assigned to both {ExistingComponent} and {Component.Name}");
			}
		}
	}

	private static WindowsPlatformInstallComponent FindOwner(List<WindowsPlatformInstallComponent> SortedComponents, BundleUtils.BundleSettings Bundle)
	{
		// Explicitly named bundles always go to the component that names them regardless of priority, names are validated to be unique
		WindowsPlatformInstallComponent Owner = SortedComponents.FirstOrDefault(Component => Component.BundleNames.Contains(Bundle.Name));
		if (Owner != null)
		{
			return Owner;
		}

		// Otherwise the first component by priority with a regex that claims this bundle. Sharing a priority with another claiming component
		// would leave the owner up to name order, so that is an error.
		List<WindowsPlatformInstallComponent> RegexOwners = [.. SortedComponents.Where(Component => Component.BundleRegex.Any(BundleRegex => BundleRegex.IsMatch(Bundle.Name)))];
		if (RegexOwners.Count == 0)
		{
			throw new AutomationException($"Failed to find install component for bundle '{Bundle.Name}'");
		}
		Owner = RegexOwners[0];
		List<string> TiedOwners = [.. RegexOwners.Where(Component => Component.Priority == Owner.Priority).Select(Component => Component.Name)];
		if (TiedOwners.Count > 1)
		{
			throw new AutomationException($"Bundle {Bundle.Name} is claimed by the BundleRegex of install components {string.Join(", ", TiedOwners)}, which share Priority {Owner.Priority}. Give them different priorities or change the regexes so they don't overlap");
		}
		return Owner;
	}

	private static void AssignBundles(List<WindowsPlatformInstallComponent> SortedComponents,
		IReadOnlyDictionary<string, BundleUtils.BundleSettings> Bundles,
		IReadOnlyDictionary<string, BundleUtils.BundleSubsetSettings> BundleSubsets,
		out IReadOnlyDictionary<string, WindowsPlatformInstallComponent> BundleReverseLookup)
	{
		Dictionary<string, WindowsPlatformInstallComponent> ReverseLookup = new(StringComparer.OrdinalIgnoreCase);
		Dictionary<string, string> SubsetToComponent = new(StringComparer.OrdinalIgnoreCase);
		foreach (BundleUtils.BundleSettings Bundle in Bundles.Values)
		{
			WindowsPlatformInstallComponent Owner = FindOwner(SortedComponents, Bundle);
			if (!ReverseLookup.TryAdd(Bundle.Name, Owner))
			{
				throw new AutomationException($"Bundle {Bundle.Name} is defined more than once with different casing. Use the same casing for every [InstallBundleDefinition {Bundle.Name}] section");
			}
			Owner.Bundles.Add(Bundle.Name, Bundle);
			// All bundle subsets follow their owning bundle. A subset listed by bundles in two components would be installed with both.
			foreach (string SubsetName in Bundle.Subsets)
			{
				if (BundleSubsets.TryGetValue(SubsetName, out BundleUtils.BundleSubsetSettings Subset) &&
				    ClaimUniqueValue(SubsetToComponent, Subset.Name, Owner.Name,
					    ExistingComponent => $"Bundle subset {Subset.Name} is listed by bundles in both install components {ExistingComponent} and {Owner.Name}. A subset must belong to bundles in a single component"))
				{
					Owner.BundleSubsets.Add(Subset.Name, Subset);
				}
			}
		}
		BundleReverseLookup = ReverseLookup;
	}

	private static void ValidateTags(List<WindowsPlatformInstallComponent> SortedComponents)
	{
		// Base install, optional, and ignored components share the base artifact, so a tag in more than one of them would make one component's content
		// install with another's, e.g. optional content with the base install. The empty tag is expected to be shared.
		Dictionary<string, string> BaseArtifactTagToComponent = new(StringComparer.OrdinalIgnoreCase);
		Dictionary<string, string> OptionalOrIgnoredTagToComponent = new(StringComparer.OrdinalIgnoreCase);
		foreach (WindowsPlatformInstallComponent Component in SortedComponents.Where(Component => Component.IsBaseInstall || Component.IsBaseInstallOptional || Component.IsIgnored))
		{
			foreach (string Tag in Component.GetAllTags().Where(Tag => !string.IsNullOrEmpty(Tag)).Order(StringComparer.OrdinalIgnoreCase))
			{
				// GetAllTags is case sensitive, so case only differences within a component are claimed again by the same component and allowed
				ClaimUniqueValue(BaseArtifactTagToComponent, Tag, Component.Name,
					ExistingComponent => $"Tag {Tag} is used by both {ExistingComponent} and {Component.Name}. Tags must be unique across base install, optional base install, and ignored components");
				if (!Component.IsBaseInstall)
				{
					OptionalOrIgnoredTagToComponent.TryAdd(Tag, Component.Name);
				}
			}

			// Files are tagged with their bundle tags and virtual parents, without either they are untagged and always installed with the base install
			foreach (BundleUtils.BundleSettings Bundle in Component.Bundles.Values.Where(Bundle => CanContainFiles(Bundle) && Bundle.Tags.Count == 0 && Bundle.VirtualBundleParents.Count == 0))
			{
				if (Component.IsIgnored)
				{
					throw new AutomationException($"Bundle {Bundle.Name} in ignored component {Component.Name} has no tags, so its files would be untagged and always installed with the base install. Give the bundle a tag or move it to another component");
				}
				if (Component.IsBaseInstallOptional)
				{
					Log.Logger.LogWarning("Bundle {Bundle} in optional base install component {Component} has no tags, so its files will be untagged and always installed with the base install", Bundle.Name, Component.Name);
				}
			}
		}

		// Builds without modular installs add modular DLC tags to the base install option, so a tag shared with optional or ignored content
		// would install that content with the base install
		foreach (WindowsPlatformInstallComponent Component in SortedComponents.Where(Component => Component.IsModularDLC))
		{
			foreach (string Tag in Component.GetAllTags().Where(Tag => !string.IsNullOrEmpty(Tag)).Order(StringComparer.OrdinalIgnoreCase))
			{
				if (OptionalOrIgnoredTagToComponent.TryGetValue(Tag, out string ExistingComponent))
				{
					throw new AutomationException($"Tag {Tag} is used by both modular DLC {Component.Name} and {ExistingComponent}. Builds without modular installs add modular DLC tags to the base install, so {ExistingComponent}'s content would be installed with it");
				}
			}
		}
	}

	private static void ComputeDependencies(IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components, IReadOnlyDictionary<string, BundleUtils.BundleSettings> Bundles, IReadOnlyDictionary<string, WindowsPlatformInstallComponent> BundleReverseLookup)
	{
		// Direct component dependencies first: if bundle A depends on bundle B that lives in another component, A's owning component depends on B's.
		// The reverse lookup holds every bundle (AssignBundles throws otherwise) and matches names case insensitively like the runtime does.
		foreach (BundleUtils.BundleSettings Bundle in Bundles.Values)
		{
			WindowsPlatformInstallComponent Owner = BundleReverseLookup[Bundle.Name];
			foreach (string DependencyName in Bundle.Dependencies)
			{
				if (!BundleReverseLookup.TryGetValue(DependencyName, out WindowsPlatformInstallComponent Dependency))
				{
					throw new AutomationException($"Bundle {Bundle.Name} depends on bundle {DependencyName}, which isn't defined. {BundleListHint}");
				}
				if (Dependency != Owner)
				{
					if (!Owner.DirectDependencyBundles.TryGetValue(Dependency.Name, out HashSet<string> BundleDependencies))
					{
						BundleDependencies = new(StringComparer.OrdinalIgnoreCase);
						Owner.DirectDependencyBundles.Add(Dependency.Name, BundleDependencies);
					}
					BundleDependencies.Add($"{Bundle.Name} -> {DependencyName}");
				}
			}
		}

		// Visit in name order so the reported cycle is stable between runs. The closure below relies on there being no cycles.
		HashSet<string> Visited = new(StringComparer.OrdinalIgnoreCase);
		List<string> DependencyStack = [];
		foreach (string ComponentName in Components.Keys.Order(StringComparer.OrdinalIgnoreCase))
		{
			CheckForCircularDependencies(Components, ComponentName, Visited, DependencyStack);
		}

		foreach (WindowsPlatformInstallComponent Component in Components.Values)
		{
			AddTransitiveDependencies(Components, Component.Name, Component.DependencySet);
		}
	}

	private static void AddTransitiveDependencies(IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components, string ComponentName, HashSet<string> OutDependencies)
	{
		foreach (string DependencyName in Components[ComponentName].DirectDependencyBundles.Keys)
		{
			// A dependency that was already added had its own dependencies added with it
			if (OutDependencies.Add(DependencyName))
			{
				AddTransitiveDependencies(Components, DependencyName, OutDependencies);
			}
		}
	}

	private static void ValidateDependencies(IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components)
	{
		WindowsPlatformInstallComponent BaseComponent = Components.Values.Single(Component => Component.IsBaseInstall);
		foreach (WindowsPlatformInstallComponent Component in Components.Values)
		{
			// Ignored content is never installed with the components that would rely on it
			if (!Component.IsIgnored)
			{
				ThrowIfDependsOn(Component, Components, Dependency => Dependency.IsIgnored, "ignored components");
			}

			// The base install is always present, so it can never rely on content from another component
			if (Component.IsBaseInstall)
			{
				ThrowIfDependsOn(Component, Components, Dependency => true, "other install components");
			}

			if (Component.IsBaseInstallOptional)
			{
				// Optional base content lives in the base artifact, so it can't rely on content split into a separate artifact
				ThrowIfDependsOn(Component, Components, Dependency => Dependency.IsModularDLC, "modular DLC components");
				// EGL options can't depend on each other, so an optional component this one relies on must add its tags to this option
				ThrowIfDependsOn(Component, Components,
					Dependency => Dependency.IsBaseInstallOptional && !Dependency.AdditionalSelectiveDownloadComponentIds.Contains(Component.SelectiveDownloadComponentId, StringComparer.OrdinalIgnoreCase),
					$"optional base install components that don't list its SelectiveDownloadComponentId {Component.SelectiveDownloadComponentId} in their AdditionalSelectiveDownloadComponentIds");
			}

			if (Component.IsModularDLC)
			{
				// Modular DLC are installed on top of the base install, so one with content must reach it through its bundle dependencies.
				// Dependencies include indirect ones, so this also covers reaching it through other components.
				if (!Component.IsEmpty && !Component.Dependencies.Contains(BaseComponent.Name))
				{
					// Show what it does depend on, since the missing link is usually a bundle dependency that points at the wrong component
					IEnumerable<string> DirectDependencyLinks = Component.DirectDependencyBundles.Keys.Order(StringComparer.OrdinalIgnoreCase)
						.Select(DependencyName => FormatDependencyLink(Components, Component.Name, DependencyName, "\t"));
					string DirectDependencies = Component.DirectDependencyBundles.Count == 0
						? "None of its bundles depend on bundles in other components."
						: $"Its direct dependencies are:{Environment.NewLine}{string.Join(Environment.NewLine, DirectDependencyLinks)}";
					throw new AutomationException($"Modular DLC component {Component.Name} must depend on the base install component {BaseComponent.Name}, directly or through other components. " +
						$"{DirectDependencies}{Environment.NewLine}{BundleListHint}");
				}
				// Optional base content may not be selected for install, so a modular DLC can't rely on it
				ThrowIfDependsOn(Component, Components, Dependency => Dependency.IsBaseInstallOptional, "optional base install components");
			}
		}
	}

	private static void ThrowIfDependsOn(WindowsPlatformInstallComponent Component, IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components,
		Func<WindowsPlatformInstallComponent, bool> IsDisallowed, string DisallowedDescription)
	{
		List<string> DisallowedDependencies = [.. Component.Dependencies.Where(DependencyName => IsDisallowed(Components[DependencyName])).Order(StringComparer.OrdinalIgnoreCase)];
		if (DisallowedDependencies.Count > 0)
		{
			// Dependencies can be indirect, so show the chain that leads to each disallowed one
			IEnumerable<string> DependencyChains = DisallowedDependencies.Select(DependencyName =>
			{
				List<string> Chain = FindDependencyChain(Components, Component.Name, DependencyName);
				return $"\t{DependencyName} through {string.Join(" -> ", Chain)}:{Environment.NewLine}{FormatDependencyChain(Components, Chain, "\t\t")}";
			});
			throw new AutomationException($"{Component.Type} component {Component.Name} cannot depend on {DisallowedDescription} but depends on {string.Join(", ", DisallowedDependencies)}. " +
				$"Bundle dependencies behind each:{Environment.NewLine}{string.Join(Environment.NewLine, DependencyChains)}{Environment.NewLine}{BundleListHint}");
		}
	}

	private static void CheckForCircularDependencies(IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components, string ComponentName, HashSet<string> Visited, List<string> DependencyStack)
	{
		// Reaching a component that is already on the stack means the chain loops back on itself
		int StackIndex = DependencyStack.FindIndex(Entry => Entry.Equals(ComponentName, StringComparison.OrdinalIgnoreCase));
		if (StackIndex != -1)
		{
			// Every bundle dependency behind a link has to go for that link to break, so report them for each link
			List<string> CycleComponents = [.. DependencyStack.Skip(StackIndex).Append(ComponentName)];
			throw new AutomationException($"Circular install component dependency found: {string.Join(" -> ", CycleComponents)}. Bundle dependencies behind each link:{Environment.NewLine}" +
				$"{FormatDependencyChain(Components, CycleComponents, "\t")}{Environment.NewLine}{BundleListHint}");
		}
		if (!Visited.Add(ComponentName))
		{
			return;
		}

		DependencyStack.Add(ComponentName);
		foreach (string DependencyName in Components[ComponentName].DirectDependencyBundles.Keys.Order(StringComparer.OrdinalIgnoreCase))
		{
			CheckForCircularDependencies(Components, DependencyName, Visited, DependencyStack);
		}
		DependencyStack.RemoveAt(DependencyStack.Count - 1);
	}

	private static List<string> FindDependencyChain(IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components, string FromComponent, string ToComponent)
	{
		// Breadth first in name order, so the shortest chain is reported and it is stable between runs
		Dictionary<string, string> ComponentToPrevious = new(StringComparer.OrdinalIgnoreCase) { [FromComponent] = null };
		Queue<string> ComponentsToVisit = new();
		ComponentsToVisit.Enqueue(FromComponent);
		while (ComponentsToVisit.TryDequeue(out string ComponentName))
		{
			if (ComponentName.Equals(ToComponent, StringComparison.OrdinalIgnoreCase))
			{
				List<string> Chain = [];
				for (string ChainComponent = ComponentName; ChainComponent != null; ChainComponent = ComponentToPrevious[ChainComponent])
				{
					Chain.Add(ChainComponent);
				}
				Chain.Reverse();
				return Chain;
			}
			foreach (string DependencyName in Components[ComponentName].DirectDependencyBundles.Keys.Order(StringComparer.OrdinalIgnoreCase))
			{
				if (ComponentToPrevious.TryAdd(DependencyName, ComponentName))
				{
					ComponentsToVisit.Enqueue(DependencyName);
				}
			}
		}
		// Should never happen, Dependencies is built from the same direct dependencies
		throw new AutomationException($"Install component {FromComponent} depends on {ToComponent}, but no chain of direct dependencies between them was found");
	}

	// One line per link in the chain, each listing the bundle dependencies behind it
	private static string FormatDependencyChain(IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components, List<string> Chain, string Indent)
	{
		return string.Join(Environment.NewLine, Enumerable.Range(0, Chain.Count - 1).Select(Index => FormatDependencyLink(Components, Chain[Index], Chain[Index + 1], Indent)));
	}

	private static string FormatDependencyLink(IReadOnlyDictionary<string, WindowsPlatformInstallComponent> Components, string ComponentName, string DependencyName, string Indent)
	{
		HashSet<string> BundleDependencies = Components[ComponentName].DirectDependencyBundles[DependencyName];
		List<string> ListedBundleDependencies = [.. BundleDependencies.Order(StringComparer.OrdinalIgnoreCase).Take(MaxListedBundleDependenciesPerLink)];
		string Remainder = BundleDependencies.Count > ListedBundleDependencies.Count ? $", and {BundleDependencies.Count - ListedBundleDependencies.Count} more" : "";
		return $"{Indent}{ComponentName} -> {DependencyName}: {string.Join(", ", ListedBundleDependencies)}{Remainder}";
	}
}
