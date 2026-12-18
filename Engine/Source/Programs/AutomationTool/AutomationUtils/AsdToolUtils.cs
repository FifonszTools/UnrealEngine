// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Serialization;
using System.Threading.Tasks;
using EpicGames.Core;
using Microsoft.Extensions.Logging;
using UnrealBuildBase;

namespace AutomationTool
{
	/// <summary>
	/// Files written by a generatesodb run, so callers can register them as build products.
	/// </summary>
	public class AsdGenerateSodbResult
	{
		/// <summary>
		/// Every file written to the SODB directory by the run.
		/// </summary>
		public List<FileReference> OutputFiles { get; set; } = new List<FileReference>();
	}

	/// <summary>
	/// Build identity a generatesodb run records next to the SODB (ASDBuild.json). A standalone PSDB compile job only
	/// has the SODB artifact, and needs this to publish to the same location the producing build's ASD.ini points at.
	/// </summary>
	public class AsdBuildInfo
	{
		/// <summary>
		/// Schema version written by this code. Readers reject any other version.
		/// </summary>
		public const int CurrentSchemaVersion = 1;

		/// <summary>
		/// File name inside the SODB directory.
		/// </summary>
		public const string FileName = "ASDBuild.json";

		static readonly JsonSerializerOptions s_jsonOptions = new JsonSerializerOptions
		{
			PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
			WriteIndented = true,
		};

		/// <summary>
		/// Schema version of the file.
		/// </summary>
		[JsonRequired]
		public int SchemaVersion { get; set; } = CurrentSchemaVersion;

		/// <summary>
		/// Identity of the application the SODB belongs to, such as its store artifact ID or project name.
		/// </summary>
		[JsonRequired]
		public string ArtifactId { get; set; }

		/// <summary>
		/// Build version the PSDBs are compiled for, recorded as their source build.
		/// </summary>
		[JsonRequired]
		public string BuildVersion { get; set; }

		/// <summary>
		/// S3 key prefix the PSDBs and their manifest are published under.
		/// </summary>
		[JsonRequired]
		public string UploadPath { get; set; }

		/// <summary>
		/// Per shader library publish: one SODB, PSDB set and manifest per library, the default group's at the base path
		/// and every other library's in &lt;base&gt;/&lt;library&gt;/. Decided once here; SODB generation, compile, upload and
		/// ASD.ini all read it from this file. Absent means false.
		/// </summary>
		public bool PerLibrary { get; set; }

		/// <summary>
		/// Creates an unpredictable publication directory, independent of the application and build version.
		/// Persist this once as a build product; all consumers must read it rather than regenerate it.
		/// </summary>
		public static AsdBuildInfo CreateWithRandomUploadPath(string artifactId, string buildVersion, string uploadRoot, bool perLibrary = false)
		{
			if (string.IsNullOrWhiteSpace(artifactId) || string.IsNullOrWhiteSpace(buildVersion))
			{
				throw new AutomationException("ASD publication identity requires a nonempty artifactId and buildVersion.");
			}
			if (!IsCanonicalKey(uploadRoot))
			{
				throw new AutomationException("ASD upload root must be a canonical relative S3 prefix, got '{0}'.", uploadRoot ?? "");
			}
			return new AsdBuildInfo
			{
				ArtifactId = artifactId,
				BuildVersion = buildVersion,
				UploadPath = uploadRoot + "/" + Convert.ToHexString(RandomNumberGenerator.GetBytes(32)).ToLowerInvariant(),
				PerLibrary = perLibrary,
			};
		}

		/// <summary>
		/// Location of the build info file in a SODB directory.
		/// </summary>
		public static FileReference GetFile(DirectoryReference sodbDir)
		{
			return FileReference.Combine(sodbDir, FileName);
		}

		/// <summary>
		/// Validates and writes the build info.
		/// </summary>
		public async Task WriteAsync(FileReference file)
		{
			Validate(file);
			await FileReference.WriteAllTextAsync(file, JsonSerializer.Serialize(this, s_jsonOptions));
		}

		/// <summary>
		/// Reads and validates build info, throwing if the file is missing, malformed or of another schema version.
		/// </summary>
		public static AsdBuildInfo Read(FileReference file)
		{
			AsdBuildInfo buildInfo;
			try
			{
				buildInfo = JsonSerializer.Deserialize<AsdBuildInfo>(FileReference.ReadAllText(file), s_jsonOptions);
			}
			catch (Exception ex) when (ex is IOException || ex is UnauthorizedAccessException || ex is JsonException)
			{
				throw new AutomationException(ex, "Missing or invalid ASD build info {0}: {1}", file.FullName, ex.Message);
			}

			if (buildInfo == null)
			{
				throw new AutomationException("ASD build info {0} is empty.", file.FullName);
			}

			buildInfo.Validate(file);
			return buildInfo;
		}

		void Validate(FileReference file)
		{
			if (SchemaVersion != CurrentSchemaVersion)
			{
				throw new AutomationException("ASD build info {0} has schemaVersion {1}; expected {2}.", file.FullName, SchemaVersion, CurrentSchemaVersion);
			}
			if (string.IsNullOrWhiteSpace(ArtifactId) || string.IsNullOrWhiteSpace(BuildVersion))
			{
				throw new AutomationException("ASD build info {0} requires a nonempty artifactId and buildVersion.", file.FullName);
			}
			if (string.IsNullOrEmpty(UploadPath))
			{
				throw new AutomationException("ASD build info {0} requires a nonempty uploadPath.", file.FullName);
			}

			if (!IsCanonicalKey(UploadPath))
			{
				throw new AutomationException("ASD build info {0} has an unsafe uploadPath '{1}'. Use URL-unreserved characters or literal '+' separated by '/'.", file.FullName, UploadPath);
			}
		}

		/// <summary>
		/// Whether a storage key uses URL-safe path characters. A literal '+' is safe in a path segment;
		/// percent escapes are excluded because HTTP layers may decode them before resolving the object key.
		/// </summary>
		internal static bool IsCanonicalKey(string key)
		{
			return IsCanonicalPath(key, bAllowEncodedPlus: false);
		}

		/// <summary>
		/// Whether a CDN-relative URL path is safe to append to a root. In addition to literal '+', allow
		/// the canonical uppercase %2B escape used to preserve '+' in a build-version path segment.
		/// </summary>
		internal static bool IsCanonicalCdnPath(string path)
		{
			return IsCanonicalPath(path, bAllowEncodedPlus: true);
		}

		static bool IsCanonicalPath(string path, bool bAllowEncodedPlus)
		{
			if (string.IsNullOrEmpty(path))
			{
				return false;
			}
			foreach (string segment in path.Split('/'))
			{
				if (segment.Length == 0 || segment == "." || segment == "..")
				{
					return false;
				}
				for (int index = 0; index < segment.Length; index++)
				{
					char character = segment[index];
					if (bAllowEncodedPlus && character == '%' && index + 2 < segment.Length
						&& segment[index + 1] == '2' && segment[index + 2] == 'B')
					{
						index += 2;
						continue;
					}

					if (!((character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z')
						|| (character >= '0' && character <= '9') || character == '-' || character == '_'
						|| character == '.' || character == '~' || character == '+'))
					{
						return false;
					}
				}
			}
			return true;
		}
	}

	/// <summary>
	/// Runs the Advanced Shader Delivery tool and derives the paths it reads and writes.
	///
	/// All ASD paths follow fixed conventions relative to a project's .uproject, so callers pass the
	/// project (and cook platform where the path is platform specific) rather than restating paths.
	/// Kept free of BuildGraph types so C# BuildGraph scripts can call it without executing tasks.
	/// </summary>
	public static class AsdToolUtils
	{
		/// <summary>
		/// Directory a generatesodb run writes to for a project.
		/// </summary>
		public static DirectoryReference GetSodbDir(FileReference projectFile)
		{
			return DirectoryReference.Combine(projectFile.Directory, "Saved", "ASD", "SODB");
		}

		/// <summary>
		/// Per library: the copy of the shader library assignment GenerateSodbAsync keeps beside the SODBs, so it travels
		/// with them to a compile from the SODB artifact.
		/// </summary>
		public static FileReference GetSodbLibraryAssignmentFile(DirectoryReference sodbDir)
		{
			return FileReference.Combine(sodbDir, "ShaderLibraryAssignment.json");
		}

		/// <summary>
		/// Directory the compiled PSDBs and their manifest are written to for a project.
		/// </summary>
		public static DirectoryReference GetPsdbDir(FileReference projectFile)
		{
			return DirectoryReference.Combine(projectFile.Directory, "Saved", "ASD", "PSDB");
		}

		/// <summary>
		/// Cooked shader bytecode directory the cooker writes for a project and cook platform.
		/// </summary>
		public static DirectoryReference GetShaderCodeDir(FileReference projectFile, string cookPlatform)
		{
			return DirectoryReference.Combine(projectFile.Directory, "Saved", "Cooked", cookPlatform, projectFile.GetFileNameWithoutAnyExtensions(), "Metadata", "ShaderLibrarySource");
		}

		/// <summary>
		/// ASD.ini path for a project. Staging picks this up and registers it as Config/ASD.ini, so it
		/// must match the location CopyBuildToStagingDirectory looks in.
		/// </summary>
		public static FileReference GetIniFile(FileReference projectFile)
		{
			return FileReference.Combine(projectFile.Directory, "Intermediate", "ASD", "ASD.ini");
		}

		/// <summary>
		/// Creates the CDN-relative directory corresponding to an S3 upload prefix. Every build publishes its
		/// default manifest at &lt;base&gt;/manifest.json; per-library builds also publish each library's manifest
		/// at &lt;base&gt;/&lt;library&gt;/manifest.json.
		/// </summary>
		public static string GetCdnBasePath(string uploadPath)
		{
			if (!AsdBuildInfo.IsCanonicalKey(uploadPath))
			{
				throw new AutomationException("Cannot create a CDN path from unsafe ASD upload path '{0}'.", uploadPath ?? "");
			}

			string basePath = uploadPath.Replace("+", "%2B");
			if (!AsdBuildInfo.IsCanonicalCdnPath(basePath))
			{
				throw new AutomationException("Generated ASD CDN path is not canonical: '{0}'.", basePath);
			}
			return basePath;
		}

		/// <summary>
		/// Writes ASD.ini, which tells the client where to download PSDBs from: PSDBBasePath, the publish
		/// directory holding the default manifest and, for per-library builds, one folder per library. Per-library
		/// builds also write PSDBLibraryManifests=true, so the client looks for library manifests.
		/// </summary>
		/// <param name="projectFile">Project whose ASD.ini is written.</param>
		/// <param name="buildInfo">Publication identity holding the upload path.</param>
		/// <param name="distributionPointsUrl">HTTPS endpoint returning the ordered CDN roots.</param>
		public static async Task<FileReference> WriteClientConfigAsync(FileReference projectFile, AsdBuildInfo buildInfo, string distributionPointsUrl)
		{
			// Without an endpoint the runtime cannot find a CDN, so a published path alone ships a build without PSDBs.
			if (!IsValidDistributionPointsUrl(distributionPointsUrl))
			{
				throw new AutomationException("ASD.ini requires an https distribution points URL, got '{0}'.", distributionPointsUrl ?? "");
			}

			FileReference iniFile = GetIniFile(projectFile);
			DirectoryReference.CreateDirectory(iniFile.Directory);

			// The path is relative to every CDN root; the runtime resolves the roots from the endpoint.
			string iniText = "[ASD]\n"
				+ "PSDBBasePath=\"" + GetCdnBasePath(buildInfo.UploadPath) + "\"\n"
				+ "DistributionPointsUrl=\"" + distributionPointsUrl + "\"\n"
				+ (buildInfo.PerLibrary ? "PSDBLibraryManifests=true\n" : "");
			await FileReference.WriteAllTextAsync(iniFile, iniText);
			return iniFile;
		}

		/// <summary>
		/// Removes ASD.ini on builds that do not publish, so a reused workspace cannot ship a previous build's path.
		/// </summary>
		public static void DeleteClientConfig(FileReference projectFile)
		{
			FileReference iniFile = GetIniFile(projectFile);
			if (FileReference.Exists(iniFile))
			{
				FileReference.Delete(iniFile);
			}
		}

		/// <summary>
		/// Central ASD compile profile file: the AutoSDK copy of
		/// //depot/CarefullyRedist/HostWin64/Win64/ASD/CompileProfiles/ASDCompileProfiles.json under UE_SDKS_ROOT.
		/// It defines the engine-wide profile names, so every stream resolves a name to the same adapter and driver set.
		/// </summary>
		public static FileReference GetCentralCompileProfileFile()
		{
			const string syncHint = "Sync //depot/CarefullyRedist/HostWin64/Win64/ASD/CompileProfiles/... into the AutoSDK, or point UE_SDKS_ROOT at an AutoSDK root that has it.";
			string sdksRoot = Environment.GetEnvironmentVariable("UE_SDKS_ROOT");
			if (string.IsNullOrEmpty(sdksRoot) || !Path.IsPathFullyQualified(sdksRoot))
			{
				throw new AutomationException($"ASD central compile profile file not found: UE_SDKS_ROOT is not set to an absolute path. {syncHint}");
			}

			FileReference profileFile = FileReference.Combine(new DirectoryReference(sdksRoot), "HostWin64", "Win64", "ASD", "CompileProfiles", "ASDCompileProfiles.json");
			if (!FileReference.Exists(profileFile))
			{
				throw new AutomationException($"ASD central compile profile file not found: {profileFile} does not exist. {syncHint}");
			}
			return profileFile;
		}

		/// <summary>
		/// Selects the compile profile file that defines a profile: the central file, or a project file that adds
		/// profile names. ASDTool reads a single file, so the selected file is passed as is rather than merged.
		/// </summary>
		/// <param name="profile">Profile name to compile. Required.</param>
		/// <param name="projectProfileFile">Optional project file adding profile names, or null.</param>
		public static FileReference ResolveCompileProfileFile(string profile, FileReference projectProfileFile)
		{
			return ResolveCompileProfileFile(profile, GetCentralCompileProfileFile(), projectProfileFile);
		}

		/// <summary>
		/// Selects the compile profile file that defines a profile, with an explicit central file.
		/// A project file may only add names: a name in both files is an error even if another profile is
		/// requested, so a central name means the same set everywhere. Names compare case-insensitively,
		/// like the ASDTool lookup.
		/// </summary>
		internal static FileReference ResolveCompileProfileFile(string profile, FileReference centralProfileFile, FileReference projectProfileFile)
		{
			HashSet<string> disabledNames = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
			List<string> centralNames = ReadCompileProfileNames(centralProfileFile, disabledNames);
			List<string> projectNames = projectProfileFile != null ? ReadCompileProfileNames(projectProfileFile, disabledNames) : new List<string>();

			List<string> redefinedNames = projectNames.Where(name => centralNames.Contains(name, StringComparer.OrdinalIgnoreCase)).ToList();
			if (redefinedNames.Count > 0)
			{
				throw new AutomationException("ASD compile profile file {0} redefines central profile(s) {1} from {2}. A project file may only add new profile names.",
					projectProfileFile, string.Join(", ", redefinedNames), centralProfileFile);
			}

			string availableNames = string.Join(", ", centralNames.Concat(projectNames));
			if (string.IsNullOrWhiteSpace(profile))
			{
				throw new AutomationException("An ASD compile profile name is required. Available profiles: {0}", availableNames);
			}

			// ASDTool exits cleanly on a disabled profile, so the step would succeed without compiling anything.
			if (disabledNames.Contains(profile))
			{
				throw new AutomationException("ASD compile profile '{0}' is disabled (Enabled=false). Select an enabled profile. Available profiles: {1}", profile, availableNames);
			}

			if (centralNames.Contains(profile, StringComparer.OrdinalIgnoreCase))
			{
				CommandUtils.Logger.LogInformation("ASD compile profile '{Profile}' from central file {File}", profile, centralProfileFile);
				return centralProfileFile;
			}
			if (projectNames.Contains(profile, StringComparer.OrdinalIgnoreCase))
			{
				CommandUtils.Logger.LogInformation("ASD compile profile '{Profile}' from project file {File}", profile, projectProfileFile);
				return projectProfileFile;
			}

			string searchedFiles = projectProfileFile != null ? $"{centralProfileFile} or {projectProfileFile}" : centralProfileFile.FullName;
			throw new AutomationException("ASD compile profile '{0}' not found in {1}. Available profiles: {2}", profile, searchedFiles, availableNames);
		}

		/// <summary>
		/// Reads the profile names of a compile profile file and adds the disabled ones to disabledNames. Fails on
		/// anything ASDTool would reject when it loads the same file, so a bad file fails here rather than in
		/// setupcompilejobs: a missing or malformed file, a profile that is not an object, a name defined twice, or
		/// a DefaultProfile. Field names compare case-insensitively, like FJsonObject.
		/// </summary>
		static List<string> ReadCompileProfileNames(FileReference profileFile, HashSet<string> disabledNames)
		{
			// Strict JSON: the UE reader in ASDTool rejects comments and trailing commas.
			JsonDocumentOptions options = new JsonDocumentOptions
			{
				AllowTrailingCommas = false,
				CommentHandling = JsonCommentHandling.Disallow,
			};

			List<string> names = new List<string>();
			try
			{
				using JsonDocument document = JsonDocument.Parse(FileReference.ReadAllText(profileFile), options);
				JsonElement root = document.RootElement;
				if (root.ValueKind != JsonValueKind.Object)
				{
					throw new AutomationException("ASD compile profile file {0} is not a JSON object.", profileFile);
				}

				// ASDTool validates DefaultProfile against the same file even when -Profile= is passed, so a stale
				// default in a project file would fail there. Every compile names its profile, so it has no use.
				if (root.EnumerateObject().Any(property => property.Name.Equals("DefaultProfile", StringComparison.OrdinalIgnoreCase)))
				{
					throw new AutomationException("ASD compile profile file {0} has a DefaultProfile. Remove it: every compile names its profile.", profileFile);
				}

				List<JsonElement> profileObjects = root.EnumerateObject()
					.Where(property => property.Name.Equals("Profiles", StringComparison.OrdinalIgnoreCase))
					.Select(property => property.Value)
					.ToList();
				if (profileObjects.Count != 1 || profileObjects[0].ValueKind != JsonValueKind.Object)
				{
					throw new AutomationException("ASD compile profile file {0} needs exactly one Profiles object.", profileFile);
				}

				// JsonDocument keeps duplicate keys, while ASDTool would silently keep only one of them.
				foreach (JsonProperty property in profileObjects[0].EnumerateObject())
				{
					if (names.Contains(property.Name, StringComparer.OrdinalIgnoreCase))
					{
						throw new AutomationException("ASD compile profile file {0} defines profile '{1}' more than once.", profileFile, property.Name);
					}
					if (property.Value.ValueKind != JsonValueKind.Object)
					{
						throw new AutomationException("ASD compile profile file {0}: profile '{1}' is not an object.", profileFile, property.Name);
					}
					names.Add(property.Name);

					bool bDisabled = property.Value.EnumerateObject().Any(field => field.Name.Equals("Enabled", StringComparison.OrdinalIgnoreCase) && field.Value.ValueKind == JsonValueKind.False);
					if (bDisabled)
					{
						disabledNames.Add(property.Name);
					}
				}

				if (names.Count == 0)
				{
					throw new AutomationException("ASD compile profile file {0} has no profiles.", profileFile);
				}
			}
			catch (Exception ex) when (ex is IOException || ex is UnauthorizedAccessException || ex is JsonException)
			{
				throw new AutomationException(ex, "Missing or invalid ASD compile profile file {0}: {1}", profileFile, ex.Message);
			}
			return names;
		}

		/// <summary>
		/// Default ASD compiler plugin store: the AutoSDK copy of
		/// //depot/CarefullyRedist/HostWin64/Win64/ASD/CompilerPlugins under UE_SDKS_ROOT. Build agents
		/// are expected to have it synced; elsewhere pass the store directory explicitly.
		/// </summary>
		public static DirectoryReference GetDefaultPluginDir()
		{
			const string syncHint = "Sync //depot/CarefullyRedist/HostWin64/Win64/ASD/CompilerPlugins/... or pass the store folder explicitly (-AsdPluginDir= on CompileASDPSDBs, PluginDir= on the CompileAsdPsdbs task).";
			string sdksRoot = Environment.GetEnvironmentVariable("UE_SDKS_ROOT");
			if (string.IsNullOrEmpty(sdksRoot) || !Path.IsPathFullyQualified(sdksRoot))
			{
				throw new AutomationException($"ASD compiler plugin store not found: UE_SDKS_ROOT is not set to an absolute path. {syncHint}");
			}

			DirectoryReference pluginDir = DirectoryReference.Combine(new DirectoryReference(sdksRoot), "HostWin64", "Win64", "ASD", "CompilerPlugins");
			if (!FileReference.Exists(FileReference.Combine(pluginDir, "ASDCompilerPlugins.json")))
			{
				throw new AutomationException($"ASD compiler plugin store not found: {pluginDir} has no ASDCompilerPlugins.json. {syncHint}");
			}
			return pluginDir;
		}

		/// <summary>
		/// Locates the prebuilt ASDTool executable.
		/// </summary>
		public static FileReference GetAsdToolExe()
		{
			FileReference asdToolExe = FileReference.Combine(Unreal.RootDirectory, "Engine", "Binaries", "Win64", "ASDTool.exe");
			if (!FileReference.Exists(asdToolExe))
			{
				throw new AutomationException("ASDTool not found at {0}", asdToolExe.FullName);
			}
			return asdToolExe;
		}

		/// <summary>
		/// Generates the SODB from cooked shader bytecode and writes the build info file the upload step needs.
		/// </summary>
		/// <param name="projectFile">Project the SODB is generated for.</param>
		/// <param name="cookPlatform">Cook platform whose cooked output feeds the SODB.</param>
		/// <param name="exeFilename">Exe filename string baked into the SODB.</param>
		/// <param name="buildInfo">Publication identity generated once and retained with the SODB.</param>
		/// <param name="shaderCodeDirOverride">Cooked shader bytecode directory, when not the conventional one.</param>
		/// <param name="outputDirOverride">SODB output directory, when not the conventional one.</param>
		/// <param name="projectStore">Explicit selected Zen cook marker, mutually exclusive with shaderCodeDirOverride.</param>
		/// <param name="libraryAssignmentFile">Shader library assignment written by the pak (IoStore staging). Required when
		/// buildInfo.PerLibrary, and only then: writes one SODB per shader library plus the default group instead of a single SODB.</param>
		/// <param name="allPartial">Also write partial programs (-AllPartial).</param>
		public static async Task<AsdGenerateSodbResult> GenerateSodbAsync(
			FileReference projectFile,
			string cookPlatform,
			string exeFilename,
			AsdBuildInfo buildInfo,
			DirectoryReference shaderCodeDirOverride = null,
			DirectoryReference outputDirOverride = null,
			FileReference projectStore = null,
			FileReference libraryAssignmentFile = null,
			bool allPartial = false)
		{
			if (projectFile == null)
			{
				throw new AutomationException("GenerateSodbAsync requires a project file.");
			}
			if (string.IsNullOrEmpty(cookPlatform))
			{
				throw new AutomationException("GenerateSodbAsync requires a cook platform.");
			}
			if (buildInfo.PerLibrary != (libraryAssignmentFile != null))
			{
				throw new AutomationException(buildInfo.PerLibrary
					? "GenerateSodbAsync: the build info is per library but no library assignment file was given."
					: "GenerateSodbAsync: a library assignment file was given but the build info is not per library.");
			}
			AsdGenerateSodbResult result = new AsdGenerateSodbResult();

			DirectoryReference outputDir = outputDirOverride ?? GetSodbDir(projectFile);
			if (projectStore != null && shaderCodeDirOverride != null)
			{
				throw new AutomationException("GenerateSodbAsync requires exactly one shader input: ProjectStore or ShaderCodeDir.");
			}
			DirectoryReference shaderCodeDir = projectStore == null ? (shaderCodeDirOverride ?? GetShaderCodeDir(projectFile, cookPlatform)) : null;

			List<string> args = new List<string>
			{
				"generatesodb",
				$"-OutputDir=\"{outputDir}\"",
				$"-Name={projectFile.GetFileNameWithoutAnyExtensions()}",
				$"-ExeFilename={exeFilename}",
				"-DirectWrite",
				"-AllCompute",
				"-Clean",
				"-NoCompress",
			};
			if (libraryAssignmentFile != null)
			{
				args.Add($"-LibraryAssignment=\"{libraryAssignmentFile}\"");
			}
			if (allPartial)
			{
				args.Add("-AllPartial");
			}

			if (projectStore != null)
			{
				// PreInit resolves project configuration before generatesodb initializes the selected cook.
				args.Add($"-Project=\"{projectFile}\"");
				args.Add($"-ProjectStore=\"{projectStore}\"");
			}
			else
			{
				args.Add($"-ShaderCodeDir=\"{shaderCodeDir}\"");
			}
			RunAsdTool(args);

			// Capture the tool's own output before writing any files of our own into the directory,
			// so the emptiness check cannot be satisfied by ASDBuild.json.
			if (DirectoryReference.Exists(outputDir))
			{
				result.OutputFiles = DirectoryReference.EnumerateFiles(outputDir, "*", SearchOption.AllDirectories).ToList();
			}

			// Fail here rather than letting an empty tag flow downstream: setupcompilejobs would
			// otherwise fail on the compile agent, pointing at the wrong node. Only SODBs count: -Clean
			// leaves other files (such as an old ASDBuild.json) in place.
			if (!result.OutputFiles.Any(file => file.HasExtension(".sodb")))
			{
				throw new AutomationException("generatesodb produced no SODB in {0}.", outputDir.FullName);
			}

			FileReference buildInfoFile = AsdBuildInfo.GetFile(outputDir);
			await buildInfo.WriteAsync(buildInfoFile);
			result.OutputFiles.Add(buildInfoFile);

			if (libraryAssignmentFile != null)
			{
				FileReference sodbAssignmentFile = GetSodbLibraryAssignmentFile(outputDir);
				if (sodbAssignmentFile != libraryAssignmentFile)
				{
					FileReference.Copy(libraryAssignmentFile, sodbAssignmentFile, true);
				}
				result.OutputFiles.Add(sodbAssignmentFile);
			}

			return result;
		}

		/// <summary>
		/// Sets up the compile jobs for a SODB and compiles the PSDBs, writing them and their manifest to
		/// the project's PSDB directory.
		/// </summary>
		/// <param name="projectFile">Project the PSDBs are compiled for.</param>
		/// <param name="cookPlatform">Cook platform the SODB was cooked for. Only validated; it does not select the compile profile file.</param>
		/// <param name="exeFilename">Exe filename string the SODB was generated with.</param>
		/// <param name="buildVersion">Source build identity recorded in the PSDBs.</param>
		/// <param name="profile">Compile profile to run, from the central file or projectProfileFile. Required.</param>
		/// <param name="traceFile">Insights trace to write, or null for no trace.</param>
		/// <param name="pluginDirOverride">ASD compiler plugin store directory, when not the AutoSDK one.</param>
		/// <param name="sodbDirOverride">SODB input directory, when not the conventional one.</param>
		/// <param name="outputDirOverride">PSDB output directory, when not the conventional one.</param>
		/// <param name="projectProfileFile">Optional project compile profile file adding names to the central file, or null.</param>
		/// <param name="existingManifest">Single SODB: baseline used by setup to select groups and write the publication plan.</param>
		/// <param name="ddcFetchOnly">Fetch cached PSOs from DDC but never put compiled ones.</param>
		/// <param name="psdbDelivery">PSDB payload delivery (File or BPT), or null to use the baseline manifest's delivery, else File.</param>
		/// <param name="existingManifestDir">Per library: baselines in the published layout (the default manifest at the root,
		/// a library's in &lt;library&gt;/), each library planned against its own. See DownloadLibraryManifests.</param>
		/// <param name="libraryAssignmentFile">Per library: the shader library assignment the SODBs were generated with. The
		/// install-on-demand libraries it lists publish an install-on-demand container instead of a PSDB file. Null uses the
		/// copy in the SODB directory (GetSodbLibraryAssignmentFile), if there is one.</param>
		/// <remarks>The mode comes from the SODB directory's ASDBuild.json (AsdBuildInfo.PerLibrary): per library, every
		/// SODB is a library with its own manifest, the default group's at &lt;output&gt;/ and every other library's under
		/// &lt;output&gt;/&lt;library&gt;/.</remarks>
		public static DirectoryReference CompilePsdbs(
			FileReference projectFile,
			string cookPlatform,
			string exeFilename,
			string buildVersion,
			string profile,
			FileReference traceFile = null,
			DirectoryReference pluginDirOverride = null,
			DirectoryReference sodbDirOverride = null,
			DirectoryReference outputDirOverride = null,
			FileReference projectProfileFile = null,
			FileReference existingManifest = null,
			bool ddcFetchOnly = false,
			string psdbDelivery = null,
			DirectoryReference existingManifestDir = null,
			FileReference libraryAssignmentFile = null)
		{
			if (projectFile == null)
			{
				throw new AutomationException("CompilePsdbs requires a project file.");
			}
			if (string.IsNullOrEmpty(cookPlatform))
			{
				throw new AutomationException("CompilePsdbs requires a cook platform.");
			}
			DirectoryReference sodbDir = sodbDirOverride ?? GetSodbDir(projectFile);
			DirectoryReference outputDir = outputDirOverride ?? GetPsdbDir(projectFile);
			return RunCompilePsdbs(sodbDir, outputDir, projectFile.GetFileNameWithoutAnyExtensions(), exeFilename,
				buildVersion, profile, traceFile, pluginDirOverride, projectProfileFile, existingManifest, ddcFetchOnly,
				psdbDelivery, existingManifestDir, libraryAssignmentFile);
		}

		/// <summary>
		/// Sets up the compile jobs for the SODBs in a directory and compiles the PSDBs into an output directory,
		/// for jobs that compile SODBs they did not generate (no project in the workspace). The application
		/// identity comes from the SODBs, or from the baseline manifest when a SODB is unchanged, so no name or
		/// exe filename is passed.
		/// </summary>
		/// <param name="sodbDir">SODB input directory with the build's ASDBuild.json (see the project overload).</param>
		/// <param name="outputDir">PSDB output directory.</param>
		/// <param name="buildVersion">Source build identity recorded in the PSDBs.</param>
		/// <param name="profile">Compile profile to run, from the central file or projectProfileFile. Required.</param>
		/// <param name="traceFile">Insights trace to write, or null for no trace.</param>
		/// <param name="pluginDirOverride">ASD compiler plugin store directory, when not the AutoSDK one.</param>
		/// <param name="projectProfileFile">Optional project compile profile file adding names to the central file.</param>
		/// <param name="existingManifest">Single SODB: baseline setup selects groups and plans the publication against.</param>
		/// <param name="ddcFetchOnly">Fetch cached PSOs from DDC but never put compiled ones.</param>
		/// <param name="psdbDelivery">PSDB payload delivery (File or BPT), or null for the baseline's, else File.</param>
		/// <param name="existingManifestDir">Per library: baselines in the published layout (DownloadLibraryManifests).</param>
		/// <param name="libraryAssignmentFile">Per library: the shader library assignment the SODBs were generated
		/// with, or null to use the copy in the SODB directory, if there is one.</param>
		public static DirectoryReference CompilePsdbs(
			DirectoryReference sodbDir,
			DirectoryReference outputDir,
			string buildVersion,
			string profile,
			FileReference traceFile = null,
			DirectoryReference pluginDirOverride = null,
			FileReference projectProfileFile = null,
			FileReference existingManifest = null,
			bool ddcFetchOnly = false,
			string psdbDelivery = null,
			DirectoryReference existingManifestDir = null,
			FileReference libraryAssignmentFile = null)
		{
			if (sodbDir == null || outputDir == null)
			{
				throw new AutomationException("CompilePsdbs requires a SODB directory and an output directory.");
			}
			return RunCompilePsdbs(sodbDir, outputDir, appName: null, exeFilename: null, buildVersion, profile,
				traceFile, pluginDirOverride, projectProfileFile, existingManifest, ddcFetchOnly, psdbDelivery,
				existingManifestDir, libraryAssignmentFile);
		}

		// appName and exeFilename go to setupcompilejobs only when given; ASDTool reads the identity from the SODB.
		static DirectoryReference RunCompilePsdbs(
			DirectoryReference sodbDir,
			DirectoryReference outputDir,
			string appName,
			string exeFilename,
			string buildVersion,
			string profile,
			FileReference traceFile,
			DirectoryReference pluginDirOverride,
			FileReference projectProfileFile,
			FileReference existingManifest,
			bool ddcFetchOnly,
			string psdbDelivery,
			DirectoryReference existingManifestDir,
			FileReference libraryAssignmentFile)
		{
			// Resolve the profile first so a bad name or file fails before ASDTool runs.
			FileReference profileFile = ResolveCompileProfileFile(profile, projectProfileFile);

			// The build info GenerateSodbAsync wrote beside the SODBs decides the mode; setupcompilejobs rejects a baseline
			// of the other form.
			bool perLibrary = AsdBuildInfo.Read(AsdBuildInfo.GetFile(sodbDir)).PerLibrary;
			if (!perLibrary && libraryAssignmentFile != null)
			{
				throw new AutomationException("CompilePsdbs: a library assignment is only valid for a per-library build.");
			}
			if (perLibrary && libraryAssignmentFile == null && FileReference.Exists(GetSodbLibraryAssignmentFile(sodbDir)))
			{
				libraryAssignmentFile = GetSodbLibraryAssignmentFile(sodbDir);
			}
			DirectoryReference pluginDir = pluginDirOverride ?? GetDefaultPluginDir();

			FileReference jobListFile = FileReference.Combine(outputDir, "compile_jobs.json");
			FileReference manifestFile = FileReference.Combine(outputDir, "manifest.json");

			List<string> setupArgs = new List<string>
			{
				"setupcompilejobs",
				$"-SODBPath=\"{sodbDir}\"",
				$"-OutputDir=\"{outputDir}\"",
				$"-PluginDir=\"{pluginDir}\"",
				$"-CompileProfileFile=\"{profileFile}\"",
				$"-Profile=\"{profile}\"",
			};
			if (!string.IsNullOrEmpty(appName))
			{
				setupArgs.Add($"-Name={appName}");
			}
			if (!string.IsNullOrEmpty(exeFilename))
			{
				setupArgs.Add($"-ExeFilename={exeFilename}");
			}
			if (existingManifest != null)
			{
				setupArgs.Add($"-ExistingManifest=\"{existingManifest}\"");
			}
			if (existingManifestDir != null)
			{
				setupArgs.Add($"-ExistingManifestDir=\"{existingManifestDir}\"");
			}
			if (!string.IsNullOrEmpty(psdbDelivery))
			{
				setupArgs.Add($"-PSDBDelivery={psdbDelivery}");
			}
			if (perLibrary)
			{
				setupArgs.Add("-PerLibrary");
				// The same assignment compilepsdbs exports with; its groups go into the libraries' compile inputs
				if (libraryAssignmentFile != null)
				{
					setupArgs.Add($"-LibraryAssignment=\"{libraryAssignmentFile}\"");
				}
			}

			RunAsdTool(setupArgs);

			List<string> compileArgs = new List<string>
			{
				"compilepsdbs",
				$"-JobListFile=\"{jobListFile}\"",
				$"-SourceBuild={buildVersion}",
				"-UBA",
				"-DDCCache",
				"-ExclusiveRemoteShaderCompiling",
			};
			if (perLibrary)
			{
				// The default group publishes <output>/manifest.json, every other library <output>/<library>/manifest.json.
				compileArgs.Add($"-OutputDir=\"{outputDir}\"");
				if (libraryAssignmentFile != null)
				{
					compileArgs.Add($"-LibraryAssignment=\"{libraryAssignmentFile}\"");
				}
			}
			else
			{
				compileArgs.Add($"-ManifestPath=\"{manifestFile}\"");
			}

			if (ddcFetchOnly)
			{
				compileArgs.Add("-DDCFetchOnly");
			}
			if (CommandUtils.IsBuildMachine)
			{
				compileArgs.Add("-buildmachine");
			}
			if (traceFile != null)
			{
				compileArgs.Add($"-tracefile=\"{traceFile}\"");
				compileArgs.Add("-trace=default,cpu,counters,log");
			}

			RunAsdTool(compileArgs);

			return outputDir;
		}

		/// <summary>
		/// Uploads the compiled PSDBs and their manifest to S3.
		/// </summary>
		/// <param name="projectFile">Project whose PSDBs are uploaded.</param>
		/// <param name="bucket">Destination S3 bucket.</param>
		/// <param name="uploadPath">Destination S3 key prefix.</param>
		/// <param name="region">AWS region of the bucket.</param>
		/// <param name="credentialsFile">AWS credentials file.</param>
		/// <param name="credentialsProfile">AWS credentials profile.</param>
		/// <param name="inputDirOverride">PSDB input directory, when not the conventional one.</param>
		/// <param name="existingManifest">Single SODB: exact baseline used by setup; upload applies the publication plan against it.</param>
		/// <param name="perLibrary">AsdBuildInfo.PerLibrary of the build. Per library, uploads every library in the job list from
		/// &lt;input&gt;/&lt;Dir&gt; to &lt;uploadPath&gt;/&lt;Dir&gt;, the root Dir (the default group) last. The job list must agree with it.</param>
		/// <param name="existingManifestDir">Per library: the baselines setup used (CompilePsdbs existingManifestDir); each
		/// library publishes against &lt;dir&gt;/&lt;Dir&gt;/manifest.json when present.</param>
		public static void UploadPsdbs(
			FileReference projectFile,
			string bucket,
			string uploadPath,
			string region,
			string credentialsFile,
			string credentialsProfile,
			DirectoryReference inputDirOverride = null,
			FileReference existingManifest = null,
			bool perLibrary = false,
			DirectoryReference existingManifestDir = null)
		{
			if (projectFile == null)
			{
				throw new AutomationException("UploadPsdbs requires a project file.");
			}
			DirectoryReference inputDir = inputDirOverride ?? GetPsdbDir(projectFile);
			UploadPsdbs(inputDir, bucket, uploadPath, region, credentialsFile, credentialsProfile, existingManifest,
				perLibrary, existingManifestDir);
		}

		/// <summary>
		/// Uploads the compiled PSDBs and their manifest in a directory to S3, for jobs that compiled SODBs they did
		/// not generate (no project in the workspace).
		/// </summary>
		/// <param name="inputDir">PSDB directory CompilePsdbs wrote, holding compile_jobs.json.</param>
		/// <param name="bucket">Destination S3 bucket.</param>
		/// <param name="uploadPath">Destination S3 key prefix.</param>
		/// <param name="region">AWS region of the bucket.</param>
		/// <param name="credentialsFile">AWS credentials file.</param>
		/// <param name="credentialsProfile">AWS credentials profile.</param>
		/// <param name="existingManifest">Single SODB: the exact baseline setup used; the plan is applied against it.</param>
		/// <param name="perLibrary">AsdBuildInfo.PerLibrary of the build; see the project overload.</param>
		/// <param name="existingManifestDir">Per library: the baselines setup used (CompilePsdbs).</param>
		public static void UploadPsdbs(
			DirectoryReference inputDir,
			string bucket,
			string uploadPath,
			string region,
			string credentialsFile,
			string credentialsProfile,
			FileReference existingManifest = null,
			bool perLibrary = false,
			DirectoryReference existingManifestDir = null)
		{
			if (inputDir == null)
			{
				throw new AutomationException("UploadPsdbs requires an input directory.");
			}
			if (string.IsNullOrEmpty(bucket) || string.IsNullOrEmpty(region) || string.IsNullOrEmpty(uploadPath))
			{
				throw new AutomationException("UploadPsdbs requires a bucket, a region, and an upload path.");
			}
			if (string.IsNullOrEmpty(credentialsFile) || string.IsNullOrEmpty(credentialsProfile))
			{
				throw new AutomationException("UploadPsdbs requires AWS credentials: a credentials file and a credentials profile.");
			}

			// A mismatch would publish a layout the client's ASD.ini does not describe.
			List<string> libraryDirs = ReadJobListLibraryDirs(FileReference.Combine(inputDir, "compile_jobs.json"));
			if (perLibrary != (libraryDirs.Count > 0))
			{
				throw new AutomationException(perLibrary
					? "UploadPsdbs: the build is per library but the compile job list names no libraries."
					: "UploadPsdbs: the compile job list is per library but the build is not.");
			}
			if (perLibrary ? existingManifest != null : existingManifestDir != null)
			{
				throw new AutomationException(perLibrary
					? "UploadPsdbs: a per-library build takes its baselines as existingManifestDir."
					: "UploadPsdbs: a single-SODB build takes its baseline as existingManifest.");
			}
			if (perLibrary)
			{
				// Same layout locally and in S3. The root (the default manifest, when the default group has shaders) goes
				// last, after every library manifest.
				foreach (string libraryDir in libraryDirs.OrderBy(dir => dir.Length == 0))
				{
					string libraryUploadPath = GetLibraryUploadPath(uploadPath, libraryDir);
					FileReference libraryBaseline = existingManifestDir == null
						? null
						: FileReference.Combine(GetLibraryDir(existingManifestDir, libraryDir), "manifest.json");
					if (libraryBaseline != null && !FileReference.Exists(libraryBaseline))
					{
						libraryBaseline = null;
					}
					UploadPsdbFolder(GetLibraryDir(inputDir, libraryDir), bucket, libraryUploadPath, region, credentialsFile, credentialsProfile, libraryBaseline);
				}
				return;
			}

			UploadPsdbFolder(inputDir, bucket, uploadPath, region, credentialsFile, credentialsProfile, existingManifest);
		}

		/// <summary>
		/// S3 prefix of a library's publish dir under the build's upload path; the empty dir is the upload path itself.
		/// </summary>
		static string GetLibraryUploadPath(string uploadPath, string libraryDir)
		{
			string libraryUploadPath = libraryDir.Length == 0 ? uploadPath : uploadPath + "/" + libraryDir;
			if (!AsdBuildInfo.IsCanonicalKey(libraryUploadPath))
			{
				throw new AutomationException("ASD library '{0}' is not a safe upload path segment.", libraryDir);
			}
			return libraryUploadPath;
		}

		/// <summary>
		/// Local folder of a library's publish dir under root; the empty dir is root itself.
		/// </summary>
		static DirectoryReference GetLibraryDir(DirectoryReference root, string libraryDir)
		{
			return libraryDir.Length == 0 ? root : DirectoryReference.Combine(root, libraryDir);
		}

		/// <summary>
		/// Reads the publish dirs of the libraries setupcompilejobs -PerLibrary planned, each a folder under the job
		/// list's directory (empty for the default group at the root). Empty for a single-manifest job list.
		/// </summary>
		static List<string> ReadJobListLibraryDirs(FileReference jobListFile)
		{
			if (!FileReference.Exists(jobListFile))
			{
				throw new AutomationException("UploadPsdbs: missing compile job list {0}.", jobListFile.FullName);
			}
			using JsonDocument document = JsonDocument.Parse(FileReference.ReadAllText(jobListFile));
			if (!document.RootElement.TryGetProperty("Libraries", out JsonElement libraries))
			{
				return new List<string>();
			}
			if (libraries.ValueKind != JsonValueKind.Array)
			{
				throw new AutomationException("UploadPsdbs: {0} has a Libraries field that is not an array.", jobListFile.FullName);
			}
			List<string> libraryDirs = new List<string>();
			foreach (JsonElement library in libraries.EnumerateArray())
			{
				if (library.ValueKind != JsonValueKind.Object || !library.TryGetProperty("Dir", out JsonElement dir) || dir.ValueKind != JsonValueKind.String)
				{
					throw new AutomationException("UploadPsdbs: {0} has a library without a Dir; rerun setupcompilejobs.", jobListFile.FullName);
				}
				libraryDirs.Add(dir.GetString());
			}
			return libraryDirs;
		}

		/// <summary>
		/// Runs uploadpsdbs for one folder holding a publish plan and its PSDBs.
		/// </summary>
		static void UploadPsdbFolder(DirectoryReference inputDir, string bucket, string uploadPath, string region,
			string credentialsFile, string credentialsProfile, FileReference existingManifest)
		{
			FileReference publishPlanFile = FileReference.Combine(inputDir, "publish_plan.json");

			List<string> args = new List<string>
			{
				"uploadpsdbs",
				$"-InputDir=\"{inputDir}\"",
				$"-PublishPlan=\"{publishPlanFile}\"",
				$"-Bucket={bucket}",
				$"-UploadPath={uploadPath}",
				$"-Region={region}",
				$"-CredentialsFile=\"{credentialsFile}\"",
				$"-CredentialsProfile={credentialsProfile}",
			};
			if (existingManifest != null)
			{
				args.Add($"-ExistingManifest=\"{existingManifest}\"");
			}

			RunAsdTool(args);
		}

		/// <summary>
		/// Downloads and validates the PSDB manifest published in S3, writing its bytes unchanged so the
		/// update upload can compare them against the manifest in S3. Reads the origin, not the CDN.
		/// Fails on download or validation errors. With allowMissing, a confirmed absent object is recorded
		/// as JSON null; use ReadDownloadedManifest to resolve the result before compiling or publishing.
		/// </summary>
		/// <param name="bucket">S3 bucket the manifest is published to.</param>
		/// <param name="uploadPath">S3 key prefix holding manifest.json.</param>
		/// <param name="region">AWS region of the bucket.</param>
		/// <param name="credentialsFile">AWS credentials file.</param>
		/// <param name="credentialsProfile">AWS credentials profile.</param>
		/// <param name="outputFile">Local file to write the manifest to.</param>
		/// <param name="allowMissing">Record JSON null when S3 returns NoSuchKey, allowing initial publication.</param>
		public static void DownloadManifest(
			string bucket,
			string uploadPath,
			string region,
			string credentialsFile,
			string credentialsProfile,
			FileReference outputFile,
			bool allowMissing = false)
		{
			if (string.IsNullOrEmpty(bucket) || string.IsNullOrEmpty(region) || string.IsNullOrEmpty(uploadPath))
			{
				throw new AutomationException("DownloadManifest requires a bucket, a region, and an upload path.");
			}
			if (string.IsNullOrEmpty(credentialsFile) || string.IsNullOrEmpty(credentialsProfile))
			{
				throw new AutomationException("DownloadManifest requires AWS credentials: a credentials file and a credentials profile.");
			}

			List<string> args = new List<string>
			{
				"downloadmanifest",
				$"-Bucket={bucket}",
				$"-UploadPath={uploadPath}",
				$"-Region={region}",
				$"-CredentialsFile=\"{credentialsFile}\"",
				$"-CredentialsProfile={credentialsProfile}",
				$"-OutputFile=\"{outputFile}\"",
			};
			if (allowMissing)
			{
				args.Add("-AllowMissing");
			}
			RunAsdTool(args);
			ReadDownloadedManifest(outputFile, allowMissing);
		}

		/// <summary>
		/// Resolves a persisted download result to its unchanged manifest file, or null for confirmed
		/// absence when allowMissing is true. A lost or invalid result always fails, including on node retries.
		/// </summary>
		public static FileReference ReadDownloadedManifest(FileReference outputFile, bool allowMissing = false)
		{
			try
			{
				using JsonDocument result = JsonDocument.Parse(FileReference.ReadAllText(outputFile));
				if (result.RootElement.ValueKind == JsonValueKind.Object)
				{
					return outputFile;
				}
				if (allowMissing && result.RootElement.ValueKind == JsonValueKind.Null)
				{
					return null;
				}
			}
			catch (Exception ex) when (ex is IOException || ex is UnauthorizedAccessException || ex is JsonException)
			{
				throw new AutomationException(ex, "Missing or invalid ASD manifest fetch result {0}. Rerun the manifest fetch node: {1}", outputFile, ex.Message);
			}
			throw new AutomationException("Unexpected ASD manifest fetch result in {0}. Rerun the manifest fetch node.", outputFile);
		}

		/// <summary>
		/// Written into the per-library baseline folder once its fetch completed, so a retry can tell "nothing is published"
		/// (an empty folder, which temp storage does not keep) from a lost fetch. Not a manifest, so setup ignores it.
		/// </summary>
		public const string LibraryManifestsFetchResultFileName = "fetch_result.json";

		/// <summary>
		/// Per-library baselines: downloads the default manifest (&lt;uploadPath&gt;/manifest.json) and &lt;uploadPath&gt;/&lt;name&gt;/manifest.json
		/// for every SODB in sodbDir into outputDir, in the published layout setupcompilejobs -ExistingManifestDir reads. A
		/// manifest that is not published is left out; the default group's SODB has no folder of its own, so its request
		/// finds nothing. Read the result with ReadDownloadedLibraryManifests.
		/// </summary>
		public static void DownloadLibraryManifests(
			string bucket,
			string uploadPath,
			string region,
			string credentialsFile,
			string credentialsProfile,
			DirectoryReference sodbDir,
			DirectoryReference outputDir)
		{
			// Beside outputDir, not in it: setup takes every folder under outputDir holding a manifest.json as a library
			DirectoryReference fetchDir = DirectoryReference.Combine(outputDir.ParentDirectory, outputDir.GetDirectoryName() + "Fetch");
			// A retry must not keep a manifest the previous attempt found and this one does not
			foreach (DirectoryReference dir in new[] { outputDir, fetchDir })
			{
				if (DirectoryReference.Exists(dir))
				{
					DirectoryReference.Delete(dir, true);
				}
			}
			DirectoryReference.CreateDirectory(outputDir);
			DirectoryReference.CreateDirectory(fetchDir);

			List<string> folders = new List<string> { "" };
			folders.AddRange(DirectoryReference.EnumerateFiles(sodbDir, "*.sodb").Select(file => file.GetFileNameWithoutExtension()));
			List<string> foundFolders = new List<string>();
			foreach (string folder in folders)
			{
				FileReference resultFile = FileReference.Combine(fetchDir, (folder.Length == 0 ? "_root" : folder) + ".json");
				DownloadManifest(bucket, GetLibraryUploadPath(uploadPath, folder), region, credentialsFile, credentialsProfile, resultFile, allowMissing: true);
				if (ReadDownloadedManifest(resultFile, allowMissing: true) != null)
				{
					FileReference manifestFile = FileReference.Combine(GetLibraryDir(outputDir, folder), "manifest.json");
					DirectoryReference.CreateDirectory(manifestFile.Directory);
					FileReference.Copy(resultFile, manifestFile);
					foundFolders.Add(folder);
				}
			}
			DirectoryReference.Delete(fetchDir, true);
			FileReference.WriteAllText(FileReference.Combine(outputDir, LibraryManifestsFetchResultFileName), JsonSerializer.Serialize(foundFolders));
		}

		/// <summary>
		/// Resolves a DownloadLibraryManifests result: the baseline folder, or null when nothing is published. A lost or
		/// invalid result always fails, including on node retries.
		/// </summary>
		public static DirectoryReference ReadDownloadedLibraryManifests(DirectoryReference outputDir)
		{
			FileReference resultFile = FileReference.Combine(outputDir, LibraryManifestsFetchResultFileName);
			List<string> foundFolders;
			try
			{
				foundFolders = JsonSerializer.Deserialize<List<string>>(FileReference.ReadAllText(resultFile));
			}
			catch (Exception ex) when (ex is IOException || ex is UnauthorizedAccessException || ex is JsonException)
			{
				throw new AutomationException(ex, "Missing or invalid ASD manifest fetch result {0}. Rerun the manifest fetch node: {1}", resultFile, ex.Message);
			}
			if (foundFolders == null || foundFolders.Any(folder => !FileReference.Exists(FileReference.Combine(GetLibraryDir(outputDir, folder), "manifest.json"))))
			{
				throw new AutomationException("ASD manifest fetch result {0} does not match the fetched manifests. Rerun the manifest fetch node.", resultFile);
			}
			return foundFolders.Count > 0 ? outputDir : null;
		}

		/// <summary>
		/// Whether a distribution points URL is an absolute https URL that can be written into a quoted ini value.
		/// </summary>
		static bool IsValidDistributionPointsUrl(string url)
		{
			return !string.IsNullOrEmpty(url)
				&& Uri.TryCreate(url, UriKind.Absolute, out Uri uri)
				&& uri.Scheme == Uri.UriSchemeHttps
				&& string.IsNullOrEmpty(uri.UserInfo)
				&& !url.Any(character => character == '"' || char.IsWhiteSpace(character) || char.IsControl(character));
		}

		/// <summary>
		/// Runs ASDTool with the given arguments, failing the build on a non-zero exit code.
		/// </summary>
		static void RunAsdTool(List<string> args)
		{
			FileReference asdToolExe = GetAsdToolExe();

			IProcessResult result = CommandUtils.Run(asdToolExe.FullName, string.Join(" ", args), Options: CommandUtils.ERunOptions.Default);
			if (result.ExitCode != 0)
			{
				throw new AutomationException("ASDTool {0} terminated with an exit code indicating an error ({1})", args[0], result.ExitCode);
			}
		}
	}
}
