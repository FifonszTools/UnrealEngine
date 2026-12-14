// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;
using System.Xml;

namespace UnrealBuildTool.GDK
{
	/// <summary>
	/// Helper class used to manage GDK manifest identities
	/// </summary>
	public class GDKGameConfigInfo
	{
		/// Regular expression for standard Micrososoft full package name:  Name_Version_ProcessorArchitecture_ResourceId_PublisherId
		public const string PackageIdentityRegEx = @"([A-Za-z0-9\-\.]+)_(\d+\.\d+.\d+.\d+)_(x86|x64|arm|neutral)_([A-Za-z0-9\-\.]*)_([A-Za-z0-9]+)";

		/// Regular expression for standard Microsoft AUMID: Name_PublisherId!AppName
		public const string PackageAUMIDRegEx = @"([A-Za-z0-9\-\.]+)_([A-Za-z0-9]+)!(\S+)";

		/// Architecture to use when none is specified
		public const string DefaultArchitecture = "neutral";

		/// Version to use when none is specified
		public const string DefaultVersion = "0.0.0.0";

		/// The package identity. e.g. "GameName"
		public string Identity { get; protected set; }

		/// The package version. e.g. "1.0.0.0"
		public string Version { get; protected set; }

		/// The package Architecture. e.g. "neutral", "x64" etc.
		public string Architecture { get; protected set; }

		/// The package resource id. (not used on GDK)
		public string ResourceId { get; protected set; }

		/// The package publisher id. e.g. "z844xmwvfmpty"
		public string PublisherId { get; protected set; }

		/// The full Package Name. e.g. "GameName_1.0.0.0_neutral__z844xmwvfmpty"
		public string PackageFullName => Identity + "_" + Version + "_" + Architecture + "_" + ResourceId + "_" + PublisherId;

		/// The package family name. e.g. "GameName_z844xmwvfmpty"
		public string PackageFamilyName => Identity + "_" + PublisherId;

		/// only valid if we are created from a MicrosoftGame.config
		public Dictionary<string, string>? IdToExecuatable { get; }

		/// only valid if we are created from a MicrosoftGame.config or via ParseAppList
		public List<string>? AUMIDs => _internalAUMIDs;
		private readonly List<string>? _internalAUMIDs;

		/// <summary>
		/// Create empty manifest identity
		/// </summary>
		public GDKGameConfigInfo()
		{
			Identity = "";
			Version = DefaultVersion;
			Architecture = DefaultArchitecture;
			ResourceId = "";
			PublisherId = "";
		}

		/// <summary>
		/// Create a manifest based on a given package full name. e.g. "GameName_1.0.0.0_neutral__z844xmwvfmpty"
		/// </summary>
		public GDKGameConfigInfo(string inPackageFullName) : this()
		{
			if (!SetFromPackageFullName(inPackageFullName))
			{
				throw new Exception($"Invalid Package Full Name : {inPackageFullName}");
			}
		}

		/// <summary>
		/// Create a manifest identity from the given manifest file
		/// </summary>
		public GDKGameConfigInfo(FileReference manifestFile) : this()
		{
			try
			{
				// read the Identity
				XmlDocument xmlDoc = new();
				xmlDoc.Load(manifestFile.FullName);
				XmlNodeList identityNodes = xmlDoc.GetElementsByTagName("Identity");
				if (identityNodes.Count == 1)
				{
					XmlElement xmlIdentity = (XmlElement)identityNodes[0]!;
					SetFromIdentity(xmlIdentity);
				}
				else
				{
					throw new Exception($"Found more than one Identity node in manifest {manifestFile.FullName}");
				}

				// read the executables (NB. MicrosoftGame.config only... old AppXManifest.xml uses "Applications")
				XmlNodeList executableList = xmlDoc.GetElementsByTagName("ExecutableList");
				if (executableList.Count > 0)
				{
					IdToExecuatable = [];
					_internalAUMIDs = [];

					foreach (XmlNode? executable in executableList[0]!.ChildNodes)
					{
						if (executable != null)
						{
							string name = executable.Attributes!["Name"]!.Value;
							string id = executable.Attributes["Id"]!.Value;
							IdToExecuatable.Add(id, name);
							_internalAUMIDs.Add($"{PackageFamilyName}!{id}");
						}
					}
				}
			}
			catch
			{
				throw new Exception($"Unable to parse Xml manifest {manifestFile.FullName}");
			}
		}

		internal GDKGameConfigInfo(JsonElement jsonPkg) : this()
		{
			try
			{
				if (jsonPkg.TryGetStringProperty("PackageFullName", out string? packageFullName) || jsonPkg.TryGetStringProperty("FullName", out packageFullName))
				{
					if (SetFromPackageFullName(packageFullName))
					{
						if (jsonPkg.TryGetProperty("Applications", out JsonElement jsonApplications))
						{
							IdToExecuatable = [];
							_internalAUMIDs = [];

							foreach (JsonElement jsonApp in jsonApplications.EnumerateArray())
							{
								if (jsonApp.TryGetStringProperty("Aumid", out string? aumid))
								{
									_internalAUMIDs.Add(aumid);

									if (jsonApp.TryGetStringProperty("Executable", out string? executable) && jsonApp.TryGetStringProperty("Id", out string? id))
									{
										IdToExecuatable.Add(id, executable);
									}
								}
							}
						}
					}
				}
			}
			catch (Exception)
			{
			}
		}

		internal bool SetFromPackageFullName(string inPackageFullName)
		{
			Match m = Regex.Match(inPackageFullName, PackageIdentityRegEx, RegexOptions.IgnoreCase);
			if (m.Success)
			{
				Identity = m.Groups[1].Value;
				Version = m.Groups[2].Value;
				Architecture = m.Groups[3].Value;
				ResourceId = m.Groups[4].Value;
				PublisherId = m.Groups[5].Value;
			}

			return m.Success;
		}

		internal bool SetFromIdentity(XmlElement xmlIdentity)
		{
			Identity = xmlIdentity.HasAttribute("Name") ? xmlIdentity.GetAttribute("Name") : "";
			Version = xmlIdentity.HasAttribute("Version") ? xmlIdentity.GetAttribute("Version") : "";
			ResourceId = xmlIdentity.HasAttribute("ResourceId") ? xmlIdentity.GetAttribute("ResourceId") : "";

			Architecture = DefaultArchitecture;
			if (xmlIdentity.HasAttribute("ProcessorArchitecture"))
			{
				Architecture = xmlIdentity.GetAttribute("ProcessorArchitecture");
			}
			else
			{
				XmlNodeList xmlProcessorArchitectureNodes = xmlIdentity.OwnerDocument.GetElementsByTagName("ProcessorArchitecture");
				if (xmlProcessorArchitectureNodes.Count == 1)
				{
					Architecture = xmlProcessorArchitectureNodes[0]!.InnerText;
				}
			}

			string publisher = xmlIdentity.HasAttribute("Publisher") ? xmlIdentity.GetAttribute("Publisher") : "";
			PublisherId = EncodePublisherNameForPackageName(publisher);

			return true;
		}

		/// <summary>
		/// Query whether there are executables available in this manifest
		/// </summary>
		public bool HasExecutables => IdToExecuatable != null;

		/// <summary>
		/// Look up the relative path to the given executable, if it is mentioned
		/// </summary>
		/// <returns></returns>
		public string? GetExecutableRelativePath(string executableName)
		{
			if (IdToExecuatable != null)
			{
				string executableFileName = Path.GetFileName(executableName);
				foreach (KeyValuePair<string, string> pair in IdToExecuatable)
				{
					if (Path.GetFileName(pair.Value).Equals(executableFileName, StringComparison.OrdinalIgnoreCase))
					{
						return pair.Value;
					}
				}
			}

			return null;
		}

		/// <summary>
		/// Returns the AUMID for the given manifest and executable file name. e.g. GameName_z844xmwvfmpty!AppGameNameDevelopment
		/// </summary>
		public string? GetAUMIDForExecutable(string executableName)
		{
			if (IdToExecuatable != null)
			{
				string executableFileName = Path.GetFileName(executableName);
				foreach (KeyValuePair<string, string> pair in IdToExecuatable)
				{
					if (Path.GetFileName(pair.Value).Equals(executableFileName, StringComparison.OrdinalIgnoreCase))
					{
						return $"{PackageFamilyName}!{pair.Key}";
					}
				}
			}

			return null;
		}

		/// <summary>
		/// Returns the AUMID that matches the given configuration
		/// </summary>
		public string GetAUMIDForConfiguration(UnrealTargetConfiguration configuration)
		{
			if (IdToExecuatable != null && AUMIDs != null)
			{
				return GetAUMIDForConfiguration(AUMIDs, configuration);
			}
			else
			{
				throw new Exception("executable list is not available");
			}
		}

		/// <summary>
		/// Returns the executable that matches the given configuration
		/// </summary>
		public string GetExecutableForConfiguration(UnrealTargetConfiguration configuration)
		{
			if (IdToExecuatable == null)
			{
				throw new Exception("executable list is not available");
			}
			else if (IdToExecuatable.Values.Count == 0)
			{
				throw new Exception("no executables");
			}

			// the application id carries the configuration even when the executable name does not (e.g. a bootstrap executable).
			// A package with one executable per architecture (-NoBootstrapExe) has several matches: take this machine's architecture first
			string? executable = IdToExecuatable
				.Where(x => TryGetConfigurationFromAppId(x.Key, out UnrealTargetConfiguration appIdConfiguration) && appIdConfiguration == configuration)
				.OrderBy(x => IsArm64AppId(x.Key) == UnrealArch.Host.Value.bIsX64)
				.FirstOrDefault().Value;
			executable ??= IdToExecuatable.Values.FirstOrDefault(x => x.EndsWith(configuration.ToString(), StringComparison.Ordinal));
			// fall back to any executable not tagged as Dev/Test/Shipping
			executable ??= IdToExecuatable.Values.FirstOrDefault(x =>
				!x.EndsWith(@"Development", StringComparison.Ordinal) &&
				!x.EndsWith(@"Test", StringComparison.Ordinal) &&
				!x.EndsWith(@"Shipping", StringComparison.Ordinal));

			if (executable == null)
			{
				throw new Exception($"Unable to find executable for configuration {configuration} from {String.Join(',', IdToExecuatable.Values)}");
			}

			return executable!;
		}

		/// <summary>
		/// Suffix of the application id of an executable for any architecture other than x64 (ARM64 and ARM64EC)
		/// </summary>
		private const string Arm64AppIdSuffix = "ARM64";

		/// <summary>
		/// Makes the application id of an Executable in MicrosoftGame.config. e.g. AppGameNameTest, AppGameNameTestARM64
		/// </summary>
		public static string MakeAppId(string baseName, UnrealTargetConfiguration? configuration, UnrealArch? architecture = null)
		{
			string architectureSuffix = (architecture != null && !architecture.Value.bIsX64) ? Arm64AppIdSuffix : String.Empty;
			return $"App{baseName}{configuration}{architectureSuffix}";
		}

		/// <summary>
		/// Whether an application id ends with the suffix that MakeAppId adds for an architecture other than x64
		/// </summary>
		public static bool IsArm64AppId(string appId) => appId.EndsWith(Arm64AppIdSuffix, StringComparison.Ordinal);

		/// <summary>
		/// Reads the configuration from the end of an application id, in the form that MakeAppId writes. e.g. AppGameNameTest, AppGameNameTestARM64
		/// </summary>
		public static bool TryGetConfigurationFromAppId(string appId, out UnrealTargetConfiguration configuration)
		{
			// bSkipAppIdSuffixForShippingConfig is legacy and not supported here: a Shipping id without its suffix reads as the configuration that the project name ends with, if any
			string appIdWithoutArchitecture = IsArm64AppId(appId) ? appId[..^Arm64AppIdSuffix.Length] : appId;

			foreach (UnrealTargetConfiguration candidate in Enum.GetValues<UnrealTargetConfiguration>())
			{
				if (candidate != UnrealTargetConfiguration.Unknown && appIdWithoutArchitecture.EndsWith(candidate.ToString(), StringComparison.Ordinal))
				{
					configuration = candidate;
					return true;
				}
			}

			configuration = UnrealTargetConfiguration.Unknown;
			return false;
		}

		/// <summary>
		/// Returns the executable that matches the given AUMID
		/// </summary>
		public string? GetExecutableForAUMID(string aumid)
		{
			if (IdToExecuatable != null)
			{
				foreach (KeyValuePair<string, string> pair in IdToExecuatable)
				{
					string thisAUMID = $"{PackageFamilyName}!{pair.Key}";
					if (aumid.Equals(thisAUMID, StringComparison.OrdinalIgnoreCase))
					{
						return pair.Value;
					}
				}
			}

			return null;
		}

		/// <summary>
		/// Standard ToString override
		/// </summary>
		public override string ToString()
		{
			return PackageFullName;
		}

		#region Publisher encoding helper functions from Microsoft

		/// <summary>
		/// Converts a human-readable Publisher Name into the Publisher Id used by MS app manifests
		/// </summary>
		public static string EncodePublisherNameForPackageName(string publisherName)
		{
			byte[] publisherBytes = Encoding.Unicode.GetBytes(publisherName);
			byte[] publisherBytesHash = System.Security.Cryptography.SHA256.HashData(publisherBytes);

			byte[] firstBytes = new byte[8];
			Array.Copy(publisherBytesHash, 0, firstBytes, 0, 8);
			return GetBase32CharsForPackageName(firstBytes);
		}

		private static string GetBase32CharsForPackageName(byte[] bytes)
		{
			StringBuilder result = new();

			for (int byteIndex = 0; byteIndex < bytes.Length; byteIndex += 5)
			{
				byte firstByte = bytes[byteIndex];
				byte secondByte = (byteIndex + 1) < bytes.Length ? bytes[byteIndex + 1] : (byte)0;

				result.Append(ValueToDigitForPackageName((byte)((firstByte & 0xF8) >> 3)));
				result.Append(ValueToDigitForPackageName((byte)(((firstByte & 0x07) << 2) | ((secondByte & 0xC0) >> 6))));

				if (byteIndex + 1 < bytes.Length)
				{
					byte thirdByte = (byteIndex + 2) < bytes.Length ? bytes[byteIndex + 2] : (byte)0;

					result.Append(ValueToDigitForPackageName((byte)((secondByte & 0x3E) >> 1)));
					result.Append(ValueToDigitForPackageName((byte)(((secondByte & 0x01) << 4) | ((thirdByte & 0xF0) >> 4))));

					if (byteIndex + 2 < bytes.Length)
					{
						byte fourthByte = (byteIndex + 3) < bytes.Length ? bytes[byteIndex + 3] : (byte)0;

						result.Append(ValueToDigitForPackageName((byte)(((thirdByte & 0x0F) << 1) | ((fourthByte & 0x80) >> 7))));

						if (byteIndex + 3 < bytes.Length)
						{
							byte fifthByte = (byteIndex + 4) < bytes.Length ? bytes[byteIndex + 4] : (byte)0;

							result.Append(ValueToDigitForPackageName((byte)((fourthByte & 0x7C) >> 2)));
							result.Append(ValueToDigitForPackageName((byte)(((fourthByte & 0x03) << 3) | ((fifthByte & 0xE0) >> 5))));

							if (byteIndex + 4 < bytes.Length)
							{
								result.Append(ValueToDigitForPackageName((byte)(fifthByte & 0x1F)));
							}
						}
					}
				}
			}

			return result.ToString();
		}

		private static char ValueToDigitForPackageName(byte value)
		{
			if (value >= 0x20)
			{
				throw new ArgumentOutOfRangeException(nameof(value));
			}

			const string Base32DigitList = "0123456789abcdefghjkmnpqrstvwxyz";
			return Base32DigitList[value];
		}

		#endregion

		/// <summary>
		/// Returns the full package name from the given manifest. e.g.  GameName_1.0.0.0_neutral__z844xmwvfmpty
		/// </summary>
		public static string GetPackageFullNameFromManifest(string pathToManifest)
		{
			GDKGameConfigInfo manifest = new(new FileReference(pathToManifest));
			return manifest.PackageFullName;
		}

		/// <summary>
		/// Returns the package family name from the given manifest. e.g. GameName_z844xmwvfmpty
		/// </summary>
		public static string GetPackageFamilyNameFromManifest(string pathToManifest)
		{
			GDKGameConfigInfo manifest = new(new FileReference(pathToManifest));
			return manifest.PackageFamilyName;
		}

		/// <summary>
		/// Returns the AUMID for the given manifest and executable file name. e.g. GameName_z844xmwvfmpty!AppGameNameDevelopment
		/// </summary>
		public static string GetAUMIDFromManifest(string pathToManifest, string executableName, string? alternativeExecutableName = null)
		{
			GDKGameConfigInfo manifest = new(new FileReference(pathToManifest));
			string? aumid = manifest.GetAUMIDForExecutable(executableName);
			if (aumid == null && alternativeExecutableName != null)
			{
				aumid = manifest.GetAUMIDForExecutable(alternativeExecutableName);
			}
			if (aumid == null)
			{
				throw new Exception($"Unable to find AUMID for Executable {executableName} {alternativeExecutableName ?? ""} in manifest {pathToManifest}");
			}

			return aumid;
		}

		/// <summary>
		/// Returns the AUMID that matches the given configuration from a list of AUMIDs
		/// </summary>
		public static string GetAUMIDForConfiguration(IEnumerable<string> aumids, UnrealTargetConfiguration configuration)
		{
			if (!aumids.Any())
			{
				throw new Exception("No AUMIDs");
			}

			string? aumid = aumids.FirstOrDefault(a => a.EndsWith(configuration.ToString(), StringComparison.Ordinal));
			// fall back on any AUMIDs that are not tagged as Dev/Test/shipping
			aumid ??= aumids.FirstOrDefault(a =>
				!a.EndsWith(@"Development", StringComparison.Ordinal) &&
				!a.EndsWith(@"Test", StringComparison.Ordinal) &&
				!a.EndsWith(@"Shipping", StringComparison.Ordinal));

			if (aumid == null)
			{
				throw new Exception($"Unable to find AUMID for configuration {configuration} from {String.Join(',', aumids)}");
			}

			return aumid;
		}
	}

	/// <summary>
	/// Structure containing information about an installed GDK application
	/// </summary>
	public class GDKInstalledApp
	{
		/// <summary>
		/// The type of application
		/// </summary>
		public enum AppType
		{
			/// Unknown
			Unknown,

			/// Loose folder
			Staged,

			/// Installed package
			Packaged,

			/// Network share
			NetworkShare,
		};

		internal GDKInstalledApp(JsonElement jsonPkg)
		{
			GameConfig = new GDKGameConfigInfo(jsonPkg);

			DisplayName = jsonPkg.TryGetStringProperty("DisplayName", out string? temp) ? temp : "unknown";
			DeployPath = jsonPkg.TryGetStringProperty("InstallPath", out temp) || jsonPkg.TryGetStringProperty("DeployPath", out temp) || jsonPkg.TryGetStringProperty("Network", out temp) ? temp : "";

			Type = AppType.Unknown;
			IsRegistered = false;
			if (jsonPkg.TryGetStringProperty("DeployType", out temp))
			{
				string[] packageTypes = ["MSIXVC", "Package", "Install"];
				string[] stagedTypes = ["Loose", "Folder"];
				string[] networkTypes = ["Network"];
				if (packageTypes.Any(x => temp.Contains(x, StringComparison.OrdinalIgnoreCase)))
				{
					Type = AppType.Packaged;
				}
				else if (stagedTypes.Any(x => temp.Contains(x, StringComparison.OrdinalIgnoreCase)))
				{
					Type = AppType.Staged;
				}
				else if (networkTypes.Any(x => temp.Contains(x, StringComparison.OrdinalIgnoreCase)))
				{
					Type = AppType.NetworkShare;
				}
				IsRegistered = !temp.Contains("Unregistered", StringComparison.OrdinalIgnoreCase);
			}
		}

		/// core MicrosoftGame.config information
		public GDKGameConfigInfo GameConfig { get; private set; }

		/// deployment type - staged or packaged
		public AppType Type { get; private set; }

		/// registration state
		public bool IsRegistered { get; private set; }

		/// display name
		public string DisplayName { get; private set; }

		/// deployment path
		public string DeployPath { get; private set; }

		/// <inheritdoc/>
		public override string ToString()
		{
			return $"{GameConfig.PackageFullName} ({Type})";
		}

		/// <summary>
		/// Returns a list of all applications from the given app list /json output
		/// </summary>
		/// <param name="jsonAppList"></param>
		/// <returns>List of all applications</returns>
		public static IEnumerable<GDKInstalledApp> ParseAppList(JsonDocument jsonAppList)
		{
			foreach (JsonElement jsonPkg in jsonAppList.RootElement.GetProperty("Packages").EnumerateArray())
			{
				yield return new GDKInstalledApp(jsonPkg);
			}
		}
	}
}
