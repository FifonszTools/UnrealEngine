// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Diagnostics;
using System.Reflection;
using System.Text.Json;
using EpicGames.Core;
using EpicGames.UHT.Tables;
using EpicGames.UHT.Tokenizer;
using EpicGames.UHT.Types;
using EpicGames.UHT.Utils;
using Microsoft.Extensions.Logging;
using UnrealBuildBase;

namespace UnrealBuildTool.Modes
{

	/// <summary>
	/// Implement the UHT configuration interface.  Due to the configuration system being fairly embedded into
	/// UBT, the implementation must be part of UBT.
	/// </summary>
	public class UhtConfigImpl : IUhtConfig
	{
		private readonly ConfigHierarchy _ini;

		/// <summary>
		/// Types that have been renamed, treat the old deprecated name as the new name for code generation
		/// </summary>
		private readonly Dictionary<StringView, StringView> _typeRedirectMap;

		/// <summary>
		/// Meta data that have been renamed, treat the old deprecated name as the new name for code generation
		/// </summary>
		private readonly Dictionary<string, string> _metaDataRedirectMap;

		/// <summary>
		/// Supported units in the game
		/// </summary>
		private readonly HashSet<StringView> _units;

		/// <summary>
		/// Special parsed struct names that do not require a prefix
		/// </summary>
		private readonly HashSet<StringView> _structsWithNoPrefix;

		/// <summary>
		/// Special parsed struct names that have a 'T' prefix
		/// </summary>
		private readonly HashSet<StringView> _structsWithTPrefix;

		/// <summary>
		/// Mapping from 'human-readable' macro substring to # of parameters for delegate declarations
		/// Index 0 is 1 parameter, Index 1 is 2, etc...
		/// </summary>
		private readonly List<StringView> _delegateParameterCountStrings;

		/// <summary>
		/// Default version of generated code. Defaults to oldest possible, unless specified otherwise in config.
		/// </summary>
		private readonly EGeneratedCodeVersion _defaultGeneratedCodeVersion = EGeneratedCodeVersion.V1;

		/// <summary>
		/// Internal version of pointer warning for native pointers
		/// </summary>
		private readonly UhtIssueBehaviorSet _nativePointerMemberBehavior = new(UhtIssueBehavior.AllowSilently, UhtIssueBehavior.AllowSilently, UhtIssueBehavior.AllowSilently);

		/// <summary>
		/// Internal version of pointer warning for object pointers in the engine
		/// </summary>
		private readonly UhtIssueBehaviorSet _objectPtrMemberBehavior = new(UhtIssueBehavior.AllowSilently, UhtIssueBehavior.AllowSilently, UhtIssueBehavior.AllowSilently);

		/// <summary>
		/// Internal version of behavior when there is a missing generated header include
		/// </summary>
		private readonly UhtIssueBehaviorSet _missingGeneratedHeaderIncludeBehavior = new(UhtIssueBehavior.AllowSilently, UhtIssueBehavior.AllowSilently);

		/// <summary>
		/// Internal version of the behavior set when the underlying type of a regular and namespaced enum isn't set
		/// </summary>
		private readonly UhtIssueBehaviorSet _enumUnderlyingTypeNotSet = new(UhtIssueBehavior.AllowSilently, UhtIssueBehavior.AllowSilently);

		/// <summary>
		/// If true, deprecation warnings should be shown
		/// </summary>
		private readonly bool _showDeprecations = true;

		/// <summary>
		/// If true, UObject properties are enabled in RigVM
		/// </summary>
		private readonly bool _areRigVMUObjectPropertiesEnabled = false;

		/// <summary>
		/// If true, UInterface properties are enabled in RigVM
		/// </summary>
		private readonly bool _areRigVMUInterfacePropertiesEnabled = false;

		/// <summary>
		/// Collection of known documentation policies
		/// </summary>
		private readonly Dictionary<string, UhtDocumentationPolicy> _documentationPolicies = new(StringComparer.OrdinalIgnoreCase);

		/// <summary>
		/// Default documentation policy (usually empty)
		/// </summary>
		private readonly string _defaultDocumentationPolicy = "";

		/// <summary>
		/// Settings to use for the development status
		/// </summary>
		private string _valkyrieDevelopmentStatusKey = "Valkyrie_DevelopmentStatus";

		/// <summary>
		/// Settings to use for the development status
		/// </summary>
		private string _valkyrieDevelopmentStatusValueExperimental = "Experimental";

		/// <summary>
		/// Settings to use for the deprecation status
		/// </summary>
		private string _valkyrieDeprecationStatusKey = "Valkyrie_DeprecationStatus";

		/// <summary>
		/// Settings to use for the deprecation status
		/// </summary>
		private string _valkyrieDeprecationStatusValueDeprecated = "Deprecated";

		#region IUhtConfig Implementation
		/// <inheritdoc/>
		public EGeneratedCodeVersion DefaultGeneratedCodeVersion => _defaultGeneratedCodeVersion;

		/// <inheritdoc/>
		public UhtIssueBehaviorSet NativePointerMemberBehavior => _nativePointerMemberBehavior;

		/// <inheritdoc/>
		public UhtIssueBehaviorSet ObjectPtrMemberBehavior => _objectPtrMemberBehavior;

		/// <summary>
		/// If true, UObject properties are enabled in RigVM
		/// </summary>
		public bool AreRigVMUObjectPropertiesEnabled => _areRigVMUObjectPropertiesEnabled;

		/// <summary>
		/// If true, UInterface properties are enabled in RigVM
		/// </summary>
		public bool AreRigVMUInterfacePropertiesEnabled => _areRigVMUInterfacePropertiesEnabled;

		/// <summary>
		/// If true, deprecation warnings should be shown
		/// </summary>
		public bool ShowDeprecations => _showDeprecations;

		/// <inheritdoc/>
		public UhtIssueBehaviorSet MissingGeneratedHeaderIncludeBehavior => _missingGeneratedHeaderIncludeBehavior;

		/// <inheritdoc/>
		public UhtIssueBehaviorSet EnumUnderlyingTypeNotSet => _enumUnderlyingTypeNotSet;

		/// <inheritdoc/>
		public IReadOnlyDictionary<string, UhtDocumentationPolicy> DocumentationPolicies => _documentationPolicies;

		/// <inheritdoc/>
		public string DefaultDocumentationPolicy => _defaultDocumentationPolicy;

		/// <inheritdoc/>
		public string ValkyrieDevelopmentStatusKey => _valkyrieDevelopmentStatusKey;

		/// <inheritdoc/>
		public string ValkyrieDevelopmentStatusValueExperimental => _valkyrieDevelopmentStatusValueExperimental;

		/// <inheritdoc/>
		public string ValkyrieDeprecationStatusKey => _valkyrieDeprecationStatusKey;

		/// <inheritdoc/>
		public string ValkyrieDeprecationStatusValueDeprecated => _valkyrieDeprecationStatusValueDeprecated;

		/// <inheritdoc/>
		public void RedirectTypeIdentifier(ref UhtToken token)
		{
			if (!token.IsIdentifier())
			{
				throw new Exception("Attempt to redirect type identifier when the token isn't an identifier.");
			}

			if (_typeRedirectMap.TryGetValue(token.Value, out StringView redirect))
			{
				token.Value = redirect;
			}
		}

		/// <inheritdoc/>
		public bool RedirectMetaDataKey(string key, out string newKey)
		{
			if (_metaDataRedirectMap.TryGetValue(key, out string? redirect))
			{
				newKey = redirect;
				return key != newKey;
			}
			else
			{
				newKey = key;
				return false;
			}
		}

		/// <inheritdoc/>
		public bool IsValidUnits(StringView units)
		{
			return _units.Contains(units);
		}

		/// <inheritdoc/>
		public bool IsStructWithTPrefix(StringView name)
		{
			return _structsWithTPrefix.Contains(name);
		}

		/// <inheritdoc/>
		public int FindDelegateParameterCount(StringView delegateMacro)
		{
			for (int index = 0, count = _delegateParameterCountStrings.Count; index < count; ++index)
			{
				if (delegateMacro.Span.Contains(_delegateParameterCountStrings[index].Span, StringComparison.Ordinal))
				{
					return index;
				}
			}
			return -1;
		}

		/// <inheritdoc/>
		public StringView GetDelegateParameterCountString(int index)
		{
			return index >= 0 ? _delegateParameterCountStrings[index] : "";
		}

		/// <inheritdoc/>
		public bool IsExporterEnabled(string name)
		{
			_ini.GetBool("UnrealHeaderTool", name, out bool value);
			return value;
		}

		/// <inheritdoc/>
		public void Write(IMemoryWriter writer)
		{
			writer.WriteDictionary(_typeRedirectMap, (writer, key) => writer.WriteString(key.ToString()), (writer, value) => writer.WriteString(value.ToString()));
			writer.WriteDictionary(_metaDataRedirectMap, (writer, key) => writer.WriteString(key), (writer, value) => writer.WriteString(value));
			writer.WriteVariableLengthArray(_structsWithNoPrefix.ToArray(), (writer, key) => writer.WriteString(key.ToString()));
			writer.WriteVariableLengthArray(_structsWithTPrefix.ToArray(), (writer, value) => writer.WriteString(value.ToString()));
			writer.WriteVariableLengthArray(_units.ToArray(), (writer, value) => writer.WriteString(value.ToString()));
			writer.WriteVariableLengthArray(_delegateParameterCountStrings.ToArray(), (writer, value) => writer.WriteString(value.ToString()));
			writer.WriteInt32((int)_defaultGeneratedCodeVersion);
			_nativePointerMemberBehavior.Write(writer);
			_objectPtrMemberBehavior.Write(writer);
			_missingGeneratedHeaderIncludeBehavior.Write(writer);
			_enumUnderlyingTypeNotSet.Write(writer);
			writer.WriteBoolean(_areRigVMUObjectPropertiesEnabled);
			writer.WriteBoolean(_areRigVMUInterfacePropertiesEnabled);
			writer.WriteBoolean(_showDeprecations);
			writer.WriteDictionary(_documentationPolicies, (writer, key) => writer.WriteString(key.ToString()), (writer, value) => value.Write(writer));
			writer.WriteString(_defaultDocumentationPolicy);
			writer.WriteString(_valkyrieDevelopmentStatusKey);
			writer.WriteString(_valkyrieDevelopmentStatusValueExperimental);
			writer.WriteString(_valkyrieDeprecationStatusKey);
			writer.WriteString(_valkyrieDeprecationStatusValueDeprecated);
		}
		#endregion

		/// <summary>
		/// Read the UHT configuration
		/// </summary>
		/// <param name="args">Extra command line arguments</param>
		public UhtConfigImpl(CommandLineArguments args)
		{
			DirectoryReference configDirectory = DirectoryReference.Combine(Unreal.EngineDirectory, "Programs", "UnrealHeaderTool");
			_ini = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, configDirectory, BuildHostPlatform.Current.Platform, "", args.GetRawArray());

			_typeRedirectMap = GetRedirectsStringView("UnrealHeaderTool", "TypeRedirects", "OldType", "NewType");
			_metaDataRedirectMap = GetRedirectsString("CoreUObject.Metadata", "MetadataRedirects", "OldKey", "NewKey");
			_structsWithNoPrefix = GetHashSet("UnrealHeaderTool", "StructsWithNoPrefix", StringViewComparer.Ordinal);
			_structsWithTPrefix = GetHashSet("UnrealHeaderTool", "StructsWithTPrefix", StringViewComparer.Ordinal);
			_units = GetHashSet("UnrealHeaderTool", "Units", StringViewComparer.OrdinalIgnoreCase);
			_delegateParameterCountStrings = GetList("UnrealHeaderTool", "DelegateParameterCountStrings");
			_defaultGeneratedCodeVersion = GetGeneratedCodeVersion("UnrealHeaderTool", "DefaultGeneratedCodeVersion", EGeneratedCodeVersion.V1);
			_nativePointerMemberBehavior = GetIssueBehaviorSet3("UnrealHeaderTool", "NativePointerMemberBehavior", _nativePointerMemberBehavior);
			_objectPtrMemberBehavior = GetIssueBehaviorSet3("UnrealHeaderTool", "ObjectPtrMemberBehavior", _objectPtrMemberBehavior);
			_missingGeneratedHeaderIncludeBehavior = GetIssueBehaviorSet2("UnrealHeaderTool", "MissingGeneratedHeaderIncludeBehavior", _missingGeneratedHeaderIncludeBehavior);
			_enumUnderlyingTypeNotSet = GetIssueBehaviorSet2("UnrealHeaderTool", "EnumUnderlyingTypeNotSet", _enumUnderlyingTypeNotSet);
			_areRigVMUObjectPropertiesEnabled = GetBoolean("UnrealHeaderTool", "AreRigVMUObjectPropertiesEnabled", false);
			_areRigVMUInterfacePropertiesEnabled = GetBoolean("UnrealHeaderTool", "AreRigVMUInterfacePropertiesEnabled", false);
			_showDeprecations = GetBoolean("UnrealHeaderTool", "ShowDeprecations", true);
			GetDocumentationPolicies("UnrealHeaderTool", "DocumentationPolicies");
			_defaultDocumentationPolicy = GetString("UnrealHeaderTool", "DefaultDocumentationPolicy", "");
		}

		/// <summary>
		/// Read any game configuration for the editor...
		/// </summary>
		/// <param name="projectPath"></param>
		public void ProjectSpecificConfigs(string? projectPath)
		{
			if (String.IsNullOrEmpty(projectPath))
			{
				return;
			}
			DirectoryReference? projectDirectory = DirectoryReference.FromString(projectPath);
			if (projectDirectory == null)
			{
				return;
			}

			ConfigHierarchy editorConfig = ConfigCache.ReadHierarchy(ConfigHierarchyType.Editor, projectDirectory, BuildHostPlatform.Current.Platform, "");

			_valkyrieDevelopmentStatusKey = GetString(editorConfig, "/Script/Engine.ValkyrieMetaData", "DevelopmentStatusKey", _valkyrieDevelopmentStatusKey);
			_valkyrieDevelopmentStatusValueExperimental = GetString(editorConfig, "/Script/Engine.ValkyrieMetaData", "DevelopmentStatusValue_Experimental", _valkyrieDevelopmentStatusValueExperimental);
			_valkyrieDeprecationStatusKey = GetString(editorConfig, "/Script/Engine.ValkyrieMetaData", "DeprecationStatusKey", _valkyrieDeprecationStatusKey);
			_valkyrieDeprecationStatusValueDeprecated = GetString(editorConfig, "/Script/Engine.ValkyrieMetaData", "DeprecationStatusValue_Deprecated", _valkyrieDeprecationStatusValueDeprecated);
		}

		private bool GetBoolean(string sectionName, string keyName, bool defaultValue)
		{
			if (_ini.TryGetValue(sectionName, keyName, out bool value))
			{
				return value;
			}
			return defaultValue;
		}

		private string GetString(string sectionName, string keyName, string defaultValue)
		{
			return GetString(_ini, sectionName, keyName, defaultValue);
		}

		private static string GetString(ConfigHierarchy config, string sectionName, string keyName, string defaultValue)
		{
			if (config.TryGetValue(sectionName, keyName, out string? value))
			{
				return value;
			}
			return defaultValue;
		}

		private UhtIssueBehavior GetIssueBehavior(string sectionName, string keyName, UhtIssueBehavior defaultValue)
		{
			if (_ini.TryGetValue(sectionName, keyName, out string? behaviorStr))
			{
				if (!Enum.TryParse(behaviorStr, out UhtIssueBehavior value))
				{
					throw new Exception(String.Format("Unrecognized issue behavior '{0}'", behaviorStr));
				}
				return value;
			}
			return defaultValue;
		}

		private UhtIssueBehaviorSet GetIssueBehaviorSet3(string sectionName, string partialKeyName, UhtIssueBehaviorSet defaultValue)
		{
			return new UhtIssueBehaviorSet(
				GetIssueBehavior(sectionName, $"Engine{partialKeyName}", defaultValue.Engine),
				GetIssueBehavior(sectionName, $"EnginePlugin{partialKeyName}", defaultValue.EnginePlugin),
				GetIssueBehavior(sectionName, $"NonEngine{partialKeyName}", defaultValue.NonEngine));
		}

		private UhtIssueBehaviorSet GetIssueBehaviorSet2(string sectionName, string partialKeyName, UhtIssueBehaviorSet defaultValue)
		{
			return new UhtIssueBehaviorSet(
				GetIssueBehavior(sectionName, $"Engine{partialKeyName}", defaultValue.Engine),
				GetIssueBehavior(sectionName, $"NonEngine{partialKeyName}", defaultValue.NonEngine));
		}

		private EGeneratedCodeVersion GetGeneratedCodeVersion(string sectionName, string keyName, EGeneratedCodeVersion defaultValue)
		{
			if (_ini.TryGetValue(sectionName, keyName, out string? behaviorStr))
			{
				if (!Enum.TryParse(behaviorStr, out EGeneratedCodeVersion value))
				{
					throw new Exception(String.Format("Unrecognized generated code version '{0}'", behaviorStr));
				}
				return value;
			}
			return defaultValue;
		}

		private Dictionary<StringView, StringView> GetRedirectsStringView(string section, string key, string oldKeyName, string newKeyName)
		{
			Dictionary<StringView, StringView> redirects = [];

			if (_ini.TryGetValues(section, key, out IReadOnlyList<string>? stringList))
			{
				foreach (string line in stringList)
				{
					if (ConfigHierarchy.TryParse(line, out Dictionary<string, string>? properties))
					{
						if (!properties.TryGetValue(oldKeyName, out string? oldKey))
						{
							throw new Exception(String.Format("Unable to get the {0} from the {1} value", oldKeyName, key));
						}
						if (!properties.TryGetValue(newKeyName, out string? newKey))
						{
							throw new Exception(String.Format("Unable to get the {0} from the {1} value", newKeyName, key));
						}
						redirects.Add(oldKey, newKey);
					}
				}
			}
			return redirects;
		}

		private Dictionary<string, string> GetRedirectsString(string section, string key, string oldKeyName, string newKeyName)
		{
			Dictionary<string, string> redirects = [];

			if (_ini.TryGetValues(section, key, out IReadOnlyList<string>? stringList))
			{
				foreach (string line in stringList)
				{
					if (ConfigHierarchy.TryParse(line, out Dictionary<string, string>? properties))
					{
						if (!properties.TryGetValue(oldKeyName, out string? oldKey))
						{
							throw new Exception(String.Format("Unable to get the {0} from the {1} value", oldKeyName, key));
						}
						if (!properties.TryGetValue(newKeyName, out string? newKey))
						{
							throw new Exception(String.Format("Unable to get the {0} from the {1} value", newKeyName, key));
						}
						redirects.Add(oldKey, newKey);
					}
				}
			}
			return redirects;
		}

		private List<StringView> GetList(string section, string key)
		{
			List<StringView> list = [];

			if (_ini.TryGetValues(section, key, out IReadOnlyList<string>? stringList))
			{
				foreach (string value in stringList)
				{
					list.Add(new StringView(value));
				}
			}
			return list;
		}

		private HashSet<StringView> GetHashSet(string section, string key, StringViewComparer comparer)
		{
			HashSet<StringView> set = new(comparer);

			if (_ini.TryGetValues(section, key, out IReadOnlyList<string>? stringList))
			{
				foreach (string value in stringList)
				{
					set.Add(new StringView(value));
				}
			}
			return set;
		}

		private void GetDocumentationPolicies(string section, string key)
		{
			_documentationPolicies["Strict"] = new()
			{
				ClassOrStructCommentRequired = true,
				FunctionToolTipsRequired = true,
				MemberToolTipsRequired = true,
				ParameterToolTipsRequired = true,
				FloatRangesRequired = true,
			};

			_documentationPolicies["None"] = new()
			{
				ClassOrStructCommentRequired = false,
				FunctionToolTipsRequired = false,
				MemberToolTipsRequired = false,
				ParameterToolTipsRequired = false,
				FloatRangesRequired = false,
			};

			if (_ini.TryGetValues(section, key, out IReadOnlyList<string>? stringList))
			{
				foreach (string value in stringList)
				{
					if (ConfigHierarchy.TryParse(value, out Dictionary<string, string>? properties))
					{
						if (properties.TryGetValue("Name", out string? policyName))
						{
							if (!_documentationPolicies.TryGetValue(policyName, out UhtDocumentationPolicy? policy))
							{
								policy = new UhtDocumentationPolicy();
							}
							policy.ClassOrStructCommentRequired = GetPropertyBool(properties, "ClassOrStructCommentRequired", policy.ClassOrStructCommentRequired);
							policy.FunctionToolTipsRequired = GetPropertyBool(properties, "FunctionToolTipsRequired", policy.FunctionToolTipsRequired);
							policy.MemberToolTipsRequired = GetPropertyBool(properties, "MemberToolTipsRequired", policy.MemberToolTipsRequired);
							policy.ParameterToolTipsRequired = GetPropertyBool(properties, "ParameterToolTipsRequired", policy.ParameterToolTipsRequired);
							policy.FloatRangesRequired = GetPropertyBool(properties, "FloatRangesRequired", policy.FloatRangesRequired);
						}
					}
				}
			}
		}

		private static bool GetPropertyBool(Dictionary<string, string> properties, string key, bool defaultValue)
		{
			if (properties.TryGetValue(key, out string? propValueString) && ConfigHierarchy.TryParse(propValueString, out bool propValue))
			{
				return propValue;
			}
			return defaultValue;
		}
	}

	/// <summary>
	/// Global options for Unreal Header Tool
	/// </summary>
	class UhtGlobalOptions
	{
		/// <summary>
		/// User asked for help
		/// </summary>
		[CommandLine(Prefix = "-Help", Description = "Display this help.")]
		[CommandLine(Prefix = "-h")]
		[CommandLine(Prefix = "--help")]
		public bool GetHelp = false;

		[CommandLine("-Mode", Description = "Optional UBT mode used to invoke the tool")]
		public string? Mode = null;

		[CommandLine("-WarningsAsErrors", Description = "Treat warnings as errors")]
		public bool WarningsAsErrors = false;

		[CommandLine("-NoGoWide", Description = "Disable concurrent parsing and code generation")]
		public bool NoGoWide = false;

		[CommandLine("-WriteRef", Description = "Write all the output to a reference directory")]
		public bool WriteRef = false;

		[CommandLine("-VerifyRef", Description = "Write all the output to a verification directory and compare to the reference output")]
		public bool VerifyRef = false;

		[CommandLine("-FailIfGeneratedCodeChanges", Description = "Consider any changes to output files as being an error")]
		public bool FailIfGeneratedCodeChanges = false;

		[CommandLine("-NoOutput", Description = "Do not save any output files other than reference output")]
		public bool NoOutput = false;

		[CommandLine("-IncludeDebugOutput", Description = "Include extra content in generated output to assist with debugging")]
		public bool IncludeDebugOutput = false;

		[CommandLine("-NoDefaultExporters", Description = "Disable all default exporters.  Useful for when a specific exporter is to be run")]
		public bool NoDefaultExporters = false;

		[CommandLine("-EnableAllCodeGen", Description = "Include both the params and constinit code generation")]
		public bool EnableAllCodeGen = false;

		[CommandLine("-EnableInputCache", Description = "Enable the input cache in read/write mode")]
		public bool EnableInputCache = false;

		[CommandLine("-EnableInputCacheRead", Description = "Enable the input cache in read mode")]
		public bool EnableInputCacheRead = false;

		[CommandLine("-EnableInputCacheWrite", Description = "Enable the input cache in write mode")]
		public bool EnableInputCacheWrite = false;

		[CommandLine("-ReportEmptyHeaders", Description = "Report on any headers that don't contain types but were parsed")]
		public bool ReportEmptyHeaders = false;

		/// <summary>
		/// Initialize the options with the given command line arguments
		/// </summary>
		/// <param name="arguments"></param>
		public UhtGlobalOptions(CommandLineArguments arguments)
		{
			arguments.ApplyTo(this);
		}
	}

	/// <summary>
	/// Invoke UHT
	/// </summary>
	internal sealed class UnrealHeaderToolMode : IToolMode<UnrealHeaderToolMode>
	{
		public static string Name => "UnrealHeaderTool";
		public static ToolModeOptions Options => ToolModeOptions.XmlConfig | ToolModeOptions.BuildPlatforms | ToolModeOptions.ShowExecutionTime;
		public static string BaseLogName => "UnrealHeaderTool";

		/// <summary>
		/// Print (incomplete) usage information
		/// </summary>
		/// <param name="exporterTable">Defined exporters</param>
		/// <param name="config">Configuration</param>
		private static void PrintUsage(UhtExporterTable exporterTable, UhtConfigImpl config)
		{
			Console.WriteLine("UnrealBuildTool -Mode=UnrealHeaderTool [ProjectFile(.uproject) AND ManifestFile(.uhtmanifest)] -OR [\"-Target...\"] [Options]");
			Console.WriteLine("");
			Console.WriteLine("Options:");
			int longestPrefix = 0;
			foreach (FieldInfo info in typeof(UhtGlobalOptions).GetFields())
			{
				foreach (CommandLineAttribute att in info.GetCustomAttributes<CommandLineAttribute>())
				{
					if (att.Prefix != null && att.Description != null)
					{
						longestPrefix = att.Prefix.Length > longestPrefix ? att.Prefix.Length : longestPrefix;
					}
				}
			}

			foreach (UhtExporter generator in exporterTable)
			{
				longestPrefix = generator.Name.Length + 2 > longestPrefix ? generator.Name.Length + 2 : longestPrefix;
			}

			foreach (FieldInfo info in typeof(UhtGlobalOptions).GetFields())
			{
				foreach (CommandLineAttribute att in info.GetCustomAttributes<CommandLineAttribute>())
				{
					if (att.Prefix != null && att.Description != null)
					{
						Console.WriteLine($"  {att.Prefix.PadRight(longestPrefix)} :  {att.Description}");
					}
				}
			}

			Console.WriteLine("");
			Console.WriteLine("Generators: Prefix with 'no' to disable a generator");
			foreach (UhtExporter generator in exporterTable)
			{
				string isDefault = config.IsExporterEnabled(generator.Name) || generator.Options.HasAnyFlags(UhtExporterOptions.Default) ? " (Default)" : "";
				Console.WriteLine($"  -{generator.Name.PadRight(longestPrefix)} :  {generator.Description}{isDefault}");
			}
			Console.WriteLine("");
		}

		/// <summary>
		/// Execute the command
		/// </summary>
		/// <param name="arguments">Command line arguments</param>
		/// <returns>Exit code</returns>
		/// <param name="logger"></param>
		/// <remarks>
		/// Holds the code generation mutex of the app whose generated code folders the run writes to, so it never
		/// generates code at the same time as a build.
		/// </remarks>
		public Task<int> ExecuteAsync(CommandLineArguments arguments, ILogger logger) => RunAsync(arguments, null, logger);

		/// <summary>
		/// Runs UHT for a build that already holds the code generation mutex of the target
		/// </summary>
		/// <param name="arguments">Command line arguments</param>
		/// <param name="manifest">The manifest the build has just written, so it isn't read back from the file</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>Exit code</returns>
		/// <remarks>
		/// The build holds the mutex for the whole of its code generation, which also covers writing the manifest and timestamps
		/// and running VNI, so standalone runs in <see cref="ExecuteAsync"/> still wait for it. Taking it again here would deadlock,
		/// because a named mutex belongs to the thread that acquired it.
		/// </remarks>
		internal static Task<int> ExecuteForBuildAsync(CommandLineArguments arguments, UHTManifest manifest, ILogger logger) => RunAsync(arguments, manifest, logger);

		/// <summary>
		/// Runs UHT
		/// </summary>
		/// <param name="arguments">Command line arguments</param>
		/// <param name="manifest">The manifest written by a build that holds the code generation mutex, or null to read or write the manifest here and take the mutex</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>Exit code</returns>
		private static async Task<int> RunAsync(CommandLineArguments arguments, UHTManifest? manifest, ILogger logger)
		{
			IDisposable? codeGenMutex = null;
			try
			{

				// Start a time to track runtime
				Stopwatch stopwatch = new();
				stopwatch.Start();

				// Configure the manifest serializer metadata off the critical path; it otherwise
				// gets built lazily inside the serial manifest read
				if (manifest is null)
				{
					_ = Task.Run(UhtManifestFile.WarmSerializerMetadata);
				}

				// Initialize the attributes
				UhtTables tables = new();

				// Initialize the config
				UhtConfigImpl config = new(arguments);

				// Parse the global options
				UhtGlobalOptions options = new(arguments);
				int targetArgumentIndex = -1;
				if (arguments.GetPositionalArgumentCount() == 0)
				{
					for (int index = 0; index < arguments.Count; ++index)
					{
						if (arguments[index].StartsWith("-Target", StringComparison.OrdinalIgnoreCase))
						{
							targetArgumentIndex = index;
							break;
						}
					}
				}
				int requiredArgCount = targetArgumentIndex >= 0 ? 0 : 2;
				if (arguments.GetPositionalArgumentCount() != requiredArgCount || options.GetHelp)
				{
					PrintUsage(tables.ExporterTable, config);
					return options.GetHelp ? (int)CompilationResult.Succeeded : (int)CompilationResult.OtherCompilationError;
				}

				string? projectFile = null;
				string? manifestPath = null;

				if (targetArgumentIndex >= 0)
				{
					// Create the build configuration object, and read the settings
					BuildConfiguration buildConfiguration = new();
					XmlConfig.ApplyTo(buildConfiguration);
					arguments.ApplyTo(buildConfiguration);

					CommandLineArguments localArguments = new([arguments[targetArgumentIndex]]);
					List<TargetDescriptor> targetDescriptors = TargetDescriptor.ParseCommandLine(localArguments, buildConfiguration, logger);
					if (targetDescriptors.Count == 0)
					{
						logger.LogError("No target descriptors found.");
						return (int)CompilationResult.OtherCompilationError;
					}

					TargetDescriptor targetDesc = targetDescriptors[0];

					// Create the target
					UEBuildTarget target = UEBuildTarget.Create(targetDesc, buildConfiguration, logger);

					// Create the makefile for the target and export the module information
					using ISourceFileWorkingSet workingSet = new EmptySourceFileWorkingSet();

					// Create the makefile
					TargetMakefile makefile = await target.BuildAsync(buildConfiguration, workingSet, targetDesc, logger, true);

					// A build of the target writes the same manifest and generated code
					if (UEBuildTarget.GetCodeGenMutexKey(makefile) is { } codeGenKey)
					{
						codeGenMutex = UEBuildTarget.AcquireCodeGenMutex(codeGenKey, logger);
					}

					FileReference moduleInfoFileName = UHTExecution.GetUHTModuleInfoFileName(makefile, target.TargetName);
					FileReference depsFileName = UHTExecution.GetUHTDepsFileName(moduleInfoFileName);
					manifestPath = moduleInfoFileName.FullName;
					manifest = UHTExecution.WriteUHTManifest(makefile, target.TargetName, moduleInfoFileName, depsFileName);

					if (target.ProjectFile != null)
					{
						projectFile = target.ProjectFile.FullName;
					}
				}
				else
				{
					projectFile = arguments.GetPositionalArguments()[0];
					manifestPath = arguments.GetPositionalArguments()[1];

					if (manifest is null)
					{
						manifest = ReadManifest(new FileReference(manifestPath), logger);
						if (manifest is null)
						{
							return (int)CompilationResult.OtherCompilationError;
						}

						// A manifest written by a build generates code into the app's folders. Manifests that redirect every
						// output elsewhere, as IDEs do to get diagnostics for a header, don't match an app and run in parallel.
						if (UEBuildTarget.GetCodeGenMutexKey(manifest) is { } codeGenKey)
						{
							codeGenMutex = UEBuildTarget.AcquireCodeGenMutex(codeGenKey, logger);
						}
					}
				}

				string? projectPath = projectFile != null ? Path.GetDirectoryName(projectFile) : null;
				config.ProjectSpecificConfigs(projectPath);

				UhtSession session = new(logger)
				{
					Tables = tables,
					Config = config,
					FileManager = new UhtStdFileManager(),
					EngineDirectory = Unreal.EngineDirectory.FullName,
					ProjectFile = projectFile,
					ProjectDirectory = String.IsNullOrEmpty(projectPath) ? null : projectPath,
					ReferenceDirectory = FileReference.Combine(Unreal.EngineProgramSavedDirectory, "UnrealHeaderTool", "Saved", "ReferenceExports").FullName,
					VerifyDirectory = FileReference.Combine(Unreal.EngineProgramSavedDirectory, "UnrealHeaderTool", "Saved", "VerifyExports").FullName,
					WarningsAsErrors = options.WarningsAsErrors,
					GoWide = !options.NoGoWide,
					FailIfGeneratedCodeChanges = options.FailIfGeneratedCodeChanges,
					NoOutput = options.NoOutput,
					IncludeDebugOutput = options.IncludeDebugOutput,
					NoDefaultExporters = options.NoDefaultExporters,
					ReportEmptyHeaders = options.ReportEmptyHeaders,
				};

				if (options.EnableInputCacheRead | options.EnableInputCache)
				{
					session.EnableInputCacheRead = true;
				}

				if (options.EnableInputCacheWrite | options.EnableInputCache)
				{
					session.EnableInputCacheWrite = true;
				}

				if (options.EnableAllCodeGen)
				{
					session.CompiledInObjectFormat = UhtCompiledInObjectFormat.All;
				}

				if (options.WriteRef)
				{
					session.ReferenceMode = UhtReferenceMode.Reference;
				}
				else if (options.VerifyRef)
				{
					session.ReferenceMode = UhtReferenceMode.Verify;
				}

				// Read and parse
				session.Run(manifestPath!, arguments, manifest);
				session.LogMessages();

				// Generate summary message
				stopwatch.Stop();
				double elapsed = stopwatch.Elapsed.TotalSeconds;
				LogLevel level = elapsed > 5 || options.Mode != null || Unreal.IsBuildMachine() ? LogLevel.Information : LogLevel.Debug;
				if (!session.HasErrors || session.FilesWritten.Count != 0)
				{
					string actualTargetName = session.Manifest != null ? session.Manifest.TargetName : "UnknownTarget";
					UhtStdFileManager? fileManager = session.FileManager as UhtStdFileManager;
					int outputsUnchanged = fileManager?.OutputsUnchanged ?? 0;
					int outputFilesHashed = fileManager?.OutputFilesHashed ?? 0;
					if (session.EnableInputCacheRead || session.EnableInputCacheWrite)
					{
						logger.Log(level,
							"UHT processed {TargetName} in {Time} seconds, Generated Files: {FilesWritten}, Unchanged Files (skipped/hashed): {OutputsUnchanged}/{OutputFilesHashed}, Source Files Read (disk/cache): {FilesRead}/{FileCacheRead}, Cache Files (written/read): {CacheFilesWritten}/{CacheFilesRead}, Cache Skipped (fnf/version/assembly/config/corrupted) {CacheFilesSkippedFNF}/{CacheFilesSkippedVersion}/{CacheFilesSkippedAssemblyDateTime}/{CacheFilesSkippedConfigChanged}/{CacheFilesSkippedCorrupted}",
							actualTargetName, stopwatch.Elapsed.TotalSeconds, session.FilesWritten.Count, outputsUnchanged, outputFilesHashed, session.FilesRead.Count, session.FilesCacheRead.Count,
							session.CacheFilesWritten.Count, session.CacheFilesRead.Count, session.CacheFilesSkippedFNF.Count, session.CacheFilesSkippedVersion.Count,
							session.CacheFilesSkippedAssemblyDateTime.Count, session.CacheFilesSkippedConfigChanged.Count, session.CacheFilesSkippedCorrupted.Count);
					}
					else
					{
						logger.Log(level, "UHT processed {TargetName} in {Time} seconds ({TotalFilesWritten} generated files written, {OutputsUnchanged} unchanged files skipped, {OutputFilesHashed} hashed)",
							actualTargetName, stopwatch.Elapsed.TotalSeconds, session.FilesWritten.Count, outputsUnchanged, outputFilesHashed);
					}
				}
				if (session.FilesCacheReadErrors.Count != 0 || session.FilesCacheWriteErrors.Count != 0)
				{
					logger.Log(level, "UHT input cache had errors ({TotalFilesCacheReadErrors} file failed deserialization, {TotalFilesCacheReadErrors} files failed serialization)",
						session.FilesCacheReadErrors.Count, session.FilesCacheWriteErrors.Count);
				}

				return (int)(session.HasErrors ? CompilationResult.OtherCompilationError : CompilationResult.Succeeded);
			}
			catch (Exception ex)
			{
				// Unhandled exception.
				logger.LogError(ex, "Unhandled exception: {Ex}", ExceptionUtils.FormatException(ex));
				logger.LogDebug(ex, "Unhandled exception: {Ex}", ExceptionUtils.FormatExceptionDetails(ex));
				return (int)CompilationResult.OtherCompilationError;
			}
			finally
			{
				codeGenMutex?.Dispose();
			}
		}

		/// <summary>
		/// Reads a UHT manifest file, logging an error if it can't be read
		/// </summary>
		/// <param name="manifestFile">The manifest file</param>
		/// <param name="logger">Logger for output</param>
		/// <returns>The manifest, or null if it can't be read</returns>
		private static UHTManifest? ReadManifest(FileReference manifestFile, ILogger logger)
		{
			try
			{
				if (UhtManifestFile.Deserialize(FileReference.ReadAllBytes(manifestFile)) is { } manifest)
				{
					return manifest;
				}
				logger.LogError("UHT manifest '{ManifestFile}' contains null instead of a manifest", manifestFile);
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or JsonException)
			{
				logger.LogError(ex, "Unable to read UHT manifest '{ManifestFile}': {Message}", manifestFile, ex.Message);
			}
			return null;
		}
	}
}
