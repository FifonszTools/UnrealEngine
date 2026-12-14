// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;
using Microsoft.Extensions.Logging;
using System.Xml.Linq;
using UnrealBuildBase;

namespace UnrealBuildTool.GDK
{
	/// <summary>
	/// GDK-specific appx manifest generator (MicrosoftGame.config)
	/// </summary>
	public abstract class GDKGameConfigGenerator : AppXManifestGeneratorBase
	{

		/// Platform-specific target device family
		protected virtual string? TargetDeviceFamily => null;

		/// Platform-specific architecture
		protected virtual string DefaultArchitecture => "neutral";

		/// DLC plugin file to use, if any
		protected FileReference? DLCFile { get; set; }

		/// DLC package name (when generating DLC alongside the main package)
		protected string? DLCPackage { get; set; }

#pragma warning disable CA2227 // Collection properties should be read only - preserve user-facing API
		/// Cached properties for the current DLC
		protected Dictionary<string, string>? DLCConfig { get; set; }
#pragma warning restore CA2227

		/// Helper to check if we are dealing with DLC
		protected bool IsDLC => (DLCFile != null) || (DLCPackage != null);

		/// Whether we have a bootstrap exe (Windows only) - affects dependencies
		protected bool NoBootstrapExe { get; set; } = false;

		/// Curent GDKEdition
		protected static int GDKEdition => GDKExports.GetGDKVersionNumber() ?? 0;

		/// <summary>
		/// Create a manifest generator for the given platform variant.
		/// </summary>
		protected GDKGameConfigGenerator(UnrealTargetPlatform inPlatform, ILogger inLogger)
			: base(inPlatform, inLogger)
		{
		}

		/// <summary>
		/// Create a manifest for the given platform and return the list of modified files
		/// </summary>
		public static List<string>? Create(UnrealTargetPlatform platform, ILogger logger, DirectoryReference inOutputPath, string? inTargetName, FileReference? inProjectFile, IEnumerable<AppXManifestExecutable> inExecutables, bool deleteIntermediates = false, FileReference? dlcFile = null, string? dlcPackage = null, string customConfig = "", bool noBootstrapExe = true)
		{
			GDKGameConfigGenerator generator = GDKGameConfigGeneratorFactory.CreateGenerator(platform, logger);
			generator.DLCFile = dlcFile;
			generator.DLCPackage = dlcPackage;
			generator.CustomConfig = customConfig;
			generator.NoBootstrapExe = noBootstrapExe;

			List<string>? modifiedFiles = generator.CreateManifest("MicrosoftGame.config", inOutputPath, inTargetName, inProjectFile, inExecutables);

			return modifiedFiles;
		}

		/// <summary>
		/// Get the Game element
		/// </summary>
		protected virtual XElement GetGame(IEnumerable<AppXManifestExecutable> inExecutables, out string identityName)
		{
			int manifestVersion = GetManifestVersion();

			XElement game = new(XName.Get("Game"),
				new XAttribute("configVersion", manifestVersion.ToString()),
				GetIdentity(out identityName),
				GetShellVisuals(),
				GetResources()
				);

			if (!IsDLC)
			{
				game.Add(
					GetExecutableList(inExecutables),
					GetProtocolList(inExecutables)
				);

				string? titleId = GetConfigString("TitleId", null, null);
				if (titleId != null && titleId.Length > 0)
				{
					game.Add(new XElement(XName.Get("TitleId"), titleId));
				}

				string? msaAppId = GetConfigString("MSAAppId", null, null);
				if (msaAppId != null && msaAppId.Length > 0)
				{
					game.Add(new XElement(XName.Get("MSAAppId"), msaAppId));
				}

				string? storeId = GetConfigString("StoreId", null, null);
				if (storeId != null && storeId.Length > 0)
				{
					game.Add(new XElement(XName.Get("StoreId"), storeId));
				}

				// The latest guidance from Microsoft says this flag should always be included in the manifest even if it's false, and most titles should keep it false.
				bool requiresXboxLive = GetConfigBool("bRequireXboxLive", null);
				game.Add(new XElement(XName.Get("RequiresXboxLive"), requiresXboxLive));

				bool useSimplifiedUserModel = GetConfigBool("bUseSimplifiedUserModel", null);
				if (useSimplifiedUserModel)
				{
					game.Add(new XElement(XName.Get("AdvancedUserModel"), "false"));
				}
			}
			else
			{
				if (DLCConfig!.TryGetValue("StoreId", out string? storeId) && !String.IsNullOrEmpty(storeId))
				{
					game.Add(new XElement(XName.Get("StoreId"), storeId));
				}

				string? ownerStoreId = GetConfigString("StoreId", null, null);
				if (ownerStoreId != null && ownerStoreId.Length > 0)
				{
					game.Add(new XElement(XName.Get("AllowedProducts"),
						new XElement(XName.Get("AllowedProduct"), ownerStoreId)));
				}

				game.Add(new XElement(XName.Get("TargetDeviceFamilyForDLC"), TargetDeviceFamily));
			}

			return game;
		}

		/// <summary>
		/// Get the executable list element
		/// </summary>
		protected XElement GetExecutableList(IEnumerable<AppXManifestExecutable> inExecutables)
		{
			XElement executableList = new(XName.Get("ExecutableList"));

			if (!inExecutables.Any())
			{
				return executableList;
			}

			// Need exactly one exe not marked as dev only in manifest.  Most optimized exe gets non-dev.  Dependent on UnrealTargetConfiguration being ordered by optimization level.
			UnrealTargetConfiguration maxTargetConfiguration = inExecutables.MaxBy( x => x.Configuration ).Configuration;
			foreach (AppXManifestExecutable executable in inExecutables)
			{
				XElement executableElement = GetExecutable(executable, executable.Configuration != maxTargetConfiguration);
				executableList.Add(executableElement);
			}

			return executableList;
		}

		private string GetAppId(UnrealTargetConfiguration inTargetConfig, UnrealArch? inArchitecture)
		{
			bool isDevBuild = (inTargetConfig != UnrealTargetConfiguration.Shipping);
			bool skipAppIdSuffixForShippingConfig = GetConfigBool("bSkipAppIdSuffixForShippingConfig", null, false);
			bool includeConfigSuffix = isDevBuild || !skipAppIdSuffixForShippingConfig;

			string? packageBaseName = ValidateProjectBaseName(ReadIniString("ProjectName", IniSection_GeneralProjectSettings, "UEGame"));
			return GDKGameConfigInfo.MakeAppId(packageBaseName ?? String.Empty, includeConfigSuffix ? inTargetConfig : null, inArchitecture);
		}

		/// <summary>
		/// Get the executable element for the given configuration
		/// </summary>
		protected XElement GetExecutable(AppXManifestExecutable executable, bool isDevOnly)
		{
			bool isDevBuild = (executable.Configuration != UnrealTargetConfiguration.Shipping);

			string relativeExePath;
			if (Path.IsPathRooted(executable.ExecutablePath))
			{
				relativeExePath = Utils.MakePathRelativeTo(executable.ExecutablePath, Path.Combine(executable.ExecutablePath, "../../../.."));
			}
			else
			{
				relativeExePath = executable.ExecutablePath;
			}

			string appId = GetAppId(executable.Configuration, executable.Architecture);

			XElement executableElement = new(XName.Get("Executable"),
				new XAttribute("Name", relativeExePath),
				new XAttribute("Id", appId));

			string displayNameDefault = ReadIniString(IniSection_GeneralProjectSettings, "ProjectName", GetDefaultDisplayName());
			string resourceEntrySuffix = (executable.Architecture != null && executable.Architecture != UnrealArch.X64) ? executable.Architecture!.Value.ToString() : "";
			if (isDevBuild)
			{
				string executableInfo = executable.Configuration.ToString();
				if (executable.Architecture != null && executable.Architecture != UnrealArch.X64)
				{
					executableInfo += " " + executable.Architecture.ToString();
				}

				string displayNameSuffix = " (" + executableInfo + ")";
				string resourceEntryName = "ExeDisplayName" + executable.Configuration.ToString() + resourceEntrySuffix;
				string displayNameResource = AppXResources!.AddResourceString(resourceEntryName, "ApplicationDisplayName", displayNameDefault, displayNameSuffix);
				executableElement.Add(new XAttribute("OverrideDisplayName", displayNameResource));
			}
			else
			{
				string resourceEntryName = "AppDisplayName" + resourceEntrySuffix;
				string displayNameResource = AppXResources!.AddResourceString(resourceEntryName, "ApplicationDisplayName", displayNameDefault);
				executableElement.Add(new XAttribute("OverrideDisplayName", displayNameResource));
			}

			if (TargetDeviceFamily != null)
			{
				executableElement.Add(new XAttribute("TargetDeviceFamily", TargetDeviceFamily));
			}

			if (executable.Architecture != null && Platform.IsInGroup(UnrealPlatformGroup.Windows) && GDKEdition >= 251000)
			{
				executableElement.Add(new XAttribute("Architecture", executable.Architecture!.Value.bIsX64 ? "x64" : "ARM64"));
			}

			if (isDevOnly)
			{
				executableElement.Add(new XAttribute("IsDevOnly", "true"));
			}

			return executableElement;
		}

		/// <summary>
		/// Get the protocol list element
		/// </summary>
		protected XElement? GetProtocolList(IEnumerable<AppXManifestExecutable> inExecutables)
		{
			XElement? protocolList = null;

			// only supported in March GDK onwards
			if (GDKEdition >= 230300)
			{
				// if there's multiple executables in the build, need to specify which one to associate with the protocol. it must use back-slashes
				// GDK documentation is misleading: the executable is not optional when there are multiple executables
				string? defaultExecutable = null;
				if (inExecutables.Count() > 1)
				{
					AppXManifestExecutable maxExecutable = inExecutables.MaxBy( x => x.Configuration ); // select the most optimized exe
					defaultExecutable = maxExecutable.ExecutablePath.Replace('/', '\\');
				}

				List<string> protocolNames = [];

				// read protocols
				if (EngineIni!.GetArray(IniSection_PlatformTargetSettings, "UriActivationProtocols", out List<string>? uriActivationProtocols) &&
					uriActivationProtocols.Count > 0)
				{
					foreach (string rawUriActivationProtocol in uriActivationProtocols)
					{
						if (ConfigHierarchy.TryParse(rawUriActivationProtocol, out Dictionary<string, string>? uriActivationProtocol) && uriActivationProtocol.TryGetValue("RegisteredProtocol", out string? rawRegisteredProtocol))
						{
#pragma warning disable CA1308 // Normalize strings to uppercase - protocol must be lowercase
							string registeredProtocol = rawRegisteredProtocol
								.Split(':')[0]      // ignore any suffix in case someone has added a :// etc.
								.ToLowerInvariant()
							;
#pragma warning restore CA1308
							protocolNames.Add(registeredProtocol);
						}
					}
				}

				// build the protocol list element
				if (protocolNames.Count > 0)
				{
					protocolList = new XElement(XName.Get("ProtocolList"));
					foreach (string protocolName in protocolNames)
					{
						XElement protocol = new(XName.Get("Protocol"),
							new XAttribute(XName.Get("Name"), protocolName)
						);
						if (defaultExecutable != null)
						{
							protocol.Add(new XAttribute(XName.Get("Executable"), defaultExecutable));
						}

						protocolList.Add(protocol);
					}
				}
			}

			return protocolList;
		}

		

		/// <summary>
		/// Get the shell visuals element
		/// </summary>
		protected XElement GetShellVisuals()
		{
#pragma warning disable CA1308 // Normalize strings to uppercase - external format may be case-sensitive
			string foregroundTextValue = GetConfigString("ApplicationForegroundColor", null, "dark").ToLowerInvariant();
			string backgroundColorValue = GetConfigColor("ApplicationBackgroundColor", "#000040").ToLowerInvariant();
#pragma warning restore CA1308

			string publisherDisplayName = GetConfigString("PublisherDisplayName", "CompanyName", "NoPublisher");
			string defaultDisplayName = GetDefaultDisplayName(); //NB. this cannot be localized (Partner Center refuses the package otherwise)

			string descriptionDefault = ReadIniString(IniSection_GeneralProjectSettings, "Description", "");
			string descriptionResource = AppXResources!.AddResourceString("AppDescription", "ApplicationDescription", descriptionDefault);

			if (!AppXResources!.AddResourceBinaryFileReference("StoreLogo.png"))
			{
				Logger.LogWarning("Unable to stage Store logo.");
			}
			if (!AppXResources!.AddResourceBinaryFileReference("Logo.png"))
			{
				Logger.LogError("Unable to stage application logo.");
			}
			if (!AppXResources!.AddResourceBinaryFileReference("SmallLogo.png"))
			{
				Logger.LogError("Unable to stage application small logo.");
			}
			if (!AppXResources!.AddResourceBinaryFileReference("SplashScreen.png"))
			{
				Logger.LogError("Unable to stage splash screen image.");
			}
			if (!AppXResources!.AddResourceBinaryFileReference("Square480x480Logo.png"))
			{
				Logger.LogError("Unable to stage application large logo.");
			}

			XElement shellVisuals = new(XName.Get("ShellVisuals"),
				new XAttribute(XName.Get("DefaultDisplayName"), defaultDisplayName),
				new XAttribute(XName.Get("PublisherDisplayName"), publisherDisplayName),
				new XAttribute(XName.Get("StoreLogo"), BuildResourceSubPath + "\\StoreLogo.png"),
				new XAttribute(XName.Get("Square150x150Logo"), BuildResourceSubPath + "\\Logo.png"),
				new XAttribute(XName.Get("Square44x44Logo"), BuildResourceSubPath + "\\SmallLogo.png"),
				new XAttribute(XName.Get("Square480x480Logo"), BuildResourceSubPath + "\\Square480x480Logo.png"),
				new XAttribute(XName.Get("Description"), descriptionResource),
				new XAttribute(XName.Get("ForegroundText"), foregroundTextValue),
				new XAttribute(XName.Get("BackgroundColor"), backgroundColorValue),
				new XAttribute(XName.Get("SplashScreenImage"), BuildResourceSubPath + "\\SplashScreen.png")
			);

			return shellVisuals;
		}

		/// <summary>
		/// Get the default display name for the project
		/// </summary>
		protected string GetDefaultDisplayName()
		{
			if (IsDLC)
			{
				if (DLCConfig!.TryGetValue("DefaultDisplayName", out string? defaultDisplayName) && !String.IsNullOrEmpty(defaultDisplayName))
				{
					return defaultDisplayName;
				}

				if (DLCFile != null)
				{
					Logger.LogWarning("Default display name for {DLC} is not specified", DLCFile!.GetFileNameWithoutExtension());
					return DLCFile!.GetFileNameWithoutAnyExtensions();
				}

				Logger.LogWarning("Default display name for {DLC} is not specified", DLCPackage);
				return DLCPackage!;
			}
			else
			{
				string defaultName = (ProjectFile != null) ? ProjectFile.GetFileNameWithoutAnyExtensions() : (TargetName ?? "UnrealGame");

				string defaultDisplayName = GetConfigString("DefaultDisplayName", "ProjectName", defaultName);

				return defaultDisplayName;
			}
		}

		/// <summary>
		/// Gets the package identity name string for the main package, disregarding any current DLC
		/// </summary>
		/// <returns></returns>
		protected string GetMainPackageIdentityPackageName()
		{
			return base.GetIdentityPackageName();
		}

		/// <summary>
		/// Get the package identity name string
		/// </summary>
		protected override string GetIdentityPackageName()
		{
			if (IsDLC)
			{
				if (DLCConfig!.TryGetValue("PackageName", out string? packageName) && !String.IsNullOrEmpty(packageName))
				{
					return packageName;
				}

				if (DLCFile != null)
				{
					Logger.LogWarning("Package name for {DLC} is not specified", DLCFile!.GetFileNameWithoutExtension());
					return DLCFile!.GetFileNameWithoutAnyExtensions();
				}

				Logger.LogWarning("Package name for {DLC} is not specified", DLCPackage);
				return DLCPackage!;

			}

			return base.GetIdentityPackageName();
		}

		/// <summary>
		/// Get the package version string
		/// </summary>
		protected override string? GetIdentityVersionNumber()
		{
			if (IsDLC)
			{
				if (DLCConfig!.TryGetValue("PackageVersion", out string? packageVersion) && !String.IsNullOrEmpty(packageVersion))
				{
					// If specified in the project settings attempt to retrieve the current build number and increment the version number by that amount, accounting for overflows
					if (EngineIni!.GetBool(IniSection_PlatformTargetSettings, "bIncludeEngineVersionInPackageVersion", out bool includeEngineVersionInPackageVersion) && includeEngineVersionInPackageVersion)
					{
						packageVersion = IncludeBuildVersionInPackageVersion(packageVersion);
					}

					return packageVersion;
				}
			}

			return base.GetIdentityVersionNumber();
		}

		/// <summary>
		/// Manifest version. 0 = original, 1 = March 2022 GDK and above. 
		/// Note: Version 0 has been deprecated as of October 2023 GDK
		/// </summary>
		protected int GetManifestVersion()
		{
			// As of October 2023 GDK, configVersion=0 has been deprecated. As a result
			// the minimum expected manifest version is 1. 
			const int MinManifestVersion = 1;

			int result = MinManifestVersion; 

			// If developers need to use a deprecated manifest version, they can use this config
			// key to override it. 
			string? manifestVersionDeprecated = GetConfigString("ManifestVersionDeprecated", null);
			if (!String.IsNullOrEmpty(manifestVersionDeprecated))
			{
				manifestVersionDeprecated = manifestVersionDeprecated.Replace("Version", "", StringComparison.Ordinal);
				if (Int32.TryParse(manifestVersionDeprecated, out int resultOverride))
				{
					result = resultOverride;
				}
				else
				{
					Logger.LogError("Could not parse ManifestVersionDeprecated value '{ManifestVersionDeprecated}'", manifestVersionDeprecated);
				}
			}

			return result;
		}

		/// <summary>
		/// Perform any additional initialization once all parameters and configuration are ready
		/// </summary>
		protected override void PostConfigurationInit()
		{
			base.PostConfigurationInit();

			// find and cache the configuration for the selected DLC
			DLCConfig = null;
			if (IsDLC)
			{
				string dlcName = DLCPackage ?? DLCFile!.GetFileNameWithoutExtension();

				if (EngineIni!.GetArray(IniSection_PlatformTargetSettings, "DLCPackages", out List<string>? dlcPackages))
				{
					foreach (string dlcPackage in dlcPackages)
					{
						if (ConfigHierarchy.TryParse(dlcPackage, out Dictionary<string, string>? properties)
							&& properties.TryGetValue("DLCName", out string? thisDLCName)
							&& dlcName == thisDLCName)
						{
							// we have found the configuration for this DLC package
							DLCConfig = properties;
							break;
						}
					}
				}

				// create a dummy configuration if we didn't find one
				if (DLCConfig == null)
				{
					string dummyStoreId = String.Concat("0123456789bcdfghjklmnpqrstvwxzBCDFGHJKLMNPQRSTVWXZ".AsEnumerable().OrderBy(x => Guid.NewGuid()).Take(12)); // 12 random items from valid character list (real one can have duplicate chars, but this is just a dummy value)
					Logger.LogWarning("No DLC configuration for {DLCName}. Creating temporary defaults, including StoreId={DummyStoreId}", dlcName, dummyStoreId);
					DLCConfig = new Dictionary<string, string>()
					{
						{ "StoreId",             dummyStoreId },
						{ "DefaultDisplayName",  dlcName },
						{ "PackageName",         dlcName },
						{ "PackageVersion",      "1.0.0.0" },
					};
				}
			}
		}

		/// <summary>
		/// Create all the localization data. Returns whether there is any localization data
		/// </summary>
		protected override bool BuildLocalizationData()
		{
			bool result = base.BuildLocalizationData();

			// replace base strings with DLC strings
			if (DLCConfig != null)
			{
				// reset per-culture strings and make sure the default culture entry exists
				AppXResources!.ClearStrings();

				// add all default strings
				if (DLCConfig.TryGetValue("DefaultStringResources", out string? defaultStringResources) && ConfigHierarchy.TryParse(defaultStringResources, out Dictionary<string, string>? defaultStrings))
				{
					AppXResources!.AddDefaultStrings(defaultStrings);
				}

				// add per culture strings
				if (DLCConfig.TryGetValue("PerCultureResources", out string? perCultureResources) && ConfigHierarchy.TryParse(perCultureResources, out string[]? perCultureResourcesArray))
				{
					foreach (string cultureResources in perCultureResourcesArray)
					{
						if (!ConfigHierarchy.TryParse(cultureResources, out Dictionary<string, string>? cultureProperties)
							|| !cultureProperties.ContainsKey("CultureStringResources")
							|| !cultureProperties.ContainsKey("StageId"))
						{
							Logger.LogWarning("Invalid per-culture resource value: {Culture}", cultureResources);
							continue;
						}

						string stageId = cultureProperties["StageId"];
						if (String.IsNullOrEmpty(stageId))
						{
							Logger.LogWarning("Missing StageId value: {Culture}", cultureResources);
							continue;
						}

						if (!UEStageIdToAppXCultureId.TryGetValue(stageId, out string? cultureId))
						{
							Logger.LogWarning("Unknown Culture {ID} in {Culture}. Check main PerCultureResources", stageId, cultureResources);
							continue;
						}

						// read culture strings
						if (!ConfigHierarchy.TryParse(cultureProperties["CultureStringResources"], out Dictionary<string, string>? cultureStringResources))
						{
							Logger.LogError("Invalid culture string resources: \"{Culture}\". Unable to add resource entry.", cultureResources);
							continue;
						}
						AppXResources!.AddCultureStrings(cultureId, cultureStringResources);
					}
				}
			}

			// add the feature display name
			if (EngineIni!.GetArray(IniSection_PlatformTargetSettings, "IntelligentDeliveryFeatures", out List<string>? features) && features != null && features.Count > 0)
			{
				foreach (string feature in features)
				{
					if (ConfigHierarchy.TryParse(feature, out Dictionary<string, string>? featureProperties))
					{
						// verify feature id
						if (!featureProperties.TryGetValue("Id", out string? id) || id.Length == 0)
						{
							throw new InvalidDataException("Missing or invalid Id in feature");
						}
						string resourceEntryName = "Feature_" + id;

						// read the default display name and skip if it isn't set
						if (featureProperties.TryGetValue("DefaultDisplayName", out string? defaultDisplayName) && !String.IsNullOrEmpty(defaultDisplayName))
						{
							AppXResources!.AddDefaultString(resourceEntryName, defaultDisplayName);
						}
						else
						{
							continue;
						}

						// read the per-culture resources for this feature
						if (featureProperties.TryGetValue("PerCultureResources", out string? perCultureResourcesProperty))
						{
							if (!ConfigHierarchy.TryParse(perCultureResourcesProperty, out string[]? perCultureResources))
							{
								Logger.LogWarning("Invalid per-culture resources value in feature {Feature} : {Culture}", id, perCultureResourcesProperty);
								continue;
							}

							// parse all per culture resources
							foreach (string cultureResources in perCultureResources)
							{
								if (!ConfigHierarchy.TryParse(cultureResources, out Dictionary<string, string>? cultureProperties)
									|| !cultureProperties.ContainsKey("StageId")
									|| !cultureProperties.ContainsKey("DisplayName"))
								{
									Logger.LogWarning("Invalid per-culture resource value in feature {Feature} : {Culture}", id, cultureResources);
									continue;
								}

								string stageId = cultureProperties["StageId"];
								if (String.IsNullOrEmpty(stageId))
								{
									Logger.LogWarning("Missing StageId value in feature {Feature}: {Culture}", id, cultureProperties);
									continue;
								}

								if (!UEStageIdToAppXCultureId.TryGetValue(stageId, out string? cultureId))
								{
									// no explicit remap for this StageId - use it directly, same fallback as the main culture list
									cultureId = stageId;
									UEStageIdToAppXCultureId[stageId] = cultureId;
									AppXResources!.AddCulture(cultureId);
								}

								string displayName = cultureProperties["DisplayName"];
								if (!String.IsNullOrEmpty(displayName))
								{
									AppXResources!.AddCultureString(cultureId, resourceEntryName, displayName);
								}
							}
						}
					}
				}
			}

			return result;
		}

		/// <summary>
		/// Return the entire manifest element
		/// </summary>
		protected override XElement GetManifest(IEnumerable<AppXManifestExecutable> inExecutables, out string identityName)
		{
			return GetGame(inExecutables, out identityName);
		}

		/// <summary>
		/// 
		/// </summary>
		protected override void ProcessManifest(IEnumerable<AppXManifestExecutable> inExecutables, string manifestName, string manifestTargetPath, string manifestIntermediatePath)
		{
			AddResourcesForPackaging();

			base.ProcessManifest(inExecutables, manifestName, manifestTargetPath, manifestIntermediatePath);
		}

		/// <summary>
		/// Register the locations where resource binary files can be found
		/// </summary>
		protected override void PrepareResourceBinaryPaths()
		{
			// check for DLC plugin images first, in the <plugin>/Build/<plaform>/Resources/ folder (and Platform extension equivalent)
			if (DLCFile != null)
			{
				AppXResources!.ProjectBinaryResourceDirectories.Add(DirectoryReference.Combine(DLCFile.Directory, "Build", Platform.ToString(), BuildResourceSubPath));
				AppXResources!.ProjectBinaryResourceDirectories.Add(DirectoryReference.Combine(DLCFile.Directory, "Platforms", Platform.ToString(), "Build", BuildResourceSubPath));
			}

			// check for DLC package images next, in <project>/Build/<plaform>/<dlc>/Resources/ folder (and Platform extension equivalent)
			if (DLCPackage != null && ProjectFile != null)
			{
				AppXResources!.ProjectBinaryResourceDirectories.Add(DirectoryReference.Combine(ProjectFile.Directory, "Build", Platform.ToString(), DLCPackage, BuildResourceSubPath));
				AppXResources!.ProjectBinaryResourceDirectories.Add(DirectoryReference.Combine(ProjectFile.Directory, "Platforms", Platform.ToString(), "Build", DLCPackage, BuildResourceSubPath));
			}

			base.PrepareResourceBinaryPaths();
		}

		/// <summary>
		/// Perform any platform-specific processing on the manifest before it is saved
		/// </summary>
		protected void AddResourcesForPackaging()
		{
			// see if features and recipes are being used
			EngineIni!.GetBool(IniSection_PlatformTargetSettings, "bUseFeaturesAndRecipes", out bool useFeaturesAndRecipes);
			if (!useFeaturesAndRecipes)
			{
				return;
			}

			// get the list of all features
			EngineIni.GetArray(IniSection_PlatformTargetSettings, "IntelligentDeliveryFeatures", out List<string>? features);
			if (features == null || features.Count == 0)
			{
				return;
			}

			// parse all features
			foreach (string feature in features)
			{
				if (ConfigHierarchy.TryParse(feature, out Dictionary<string, string>? properties))
				{
					// verify feature id
					if (!properties.TryGetValue("Id", out string? id) || id.Length == 0)
					{
						throw new InvalidDataException("Missing or invalid Id in feature");
					}

					// copy the feature image. Image file name must match the one in GDKPackageGenerator.GenerateFeaturesAndRecipes
					// note that localized feature images are not currently supported by the GDK
					string imageFilename = "Feature_" + id + ".png";
					bool hasFeatureImage = AppXResources!.DoesDefaultResourceBinaryFileExist(imageFilename, allowEngineFallback: false);
					if (hasFeatureImage)
					{
						if (!AppXResources!.AddResourceBinaryFileReference(imageFilename, allowEngineFallback: false))
						{
							Logger.LogError("Unable to feature image {Image} for feature {Id}.", imageFilename, id);
						}
					}

					// add the string entry. note that the prefix must match the one in GDKPackageGenerator.GenerateFeaturesAndRecipes
					string resourceEntryName = "Feature_" + id;
					if (AppXResources!.HasString(resourceEntryName))
					{
						AppXResources!.AddResourceString(resourceEntryName, resourceEntryName, "");
					}
				}
			}
		}

		#region packaging resource query helper

		/// <summary>
		/// Helper to find whether there is a packaging resource file available
		/// </summary>
		public static bool DoesDefaultResourceBinaryFileExistForPlatform(FileReference projectFile, UnrealTargetPlatform platform, ILogger logger, string imageFilename, bool allowEngineFallback = true)
		{
			GDKGameConfigGenerator generator = GDKGameConfigGeneratorFactory.CreateGenerator(platform,logger);
			generator.AppXResources = new(logger, generator.GetMakePriBinaryPath());
			generator.ProjectFile = projectFile;
			generator.PrepareResourceBinaryPaths();

			return generator.AppXResources!.DoesDefaultResourceBinaryFileExist(imageFilename, allowEngineFallback);
		}

		#endregion

		#region Package name derivation code

		private void GetManifestElementsForProject(DirectoryReference inProjectDir, string? inTargetName, out string name, out string? version, out string architecture, out string resourceId, out string publisher)
		{
			// Load up INI settings. We'll use engine settings to retrieve the manifest configuration, but these may reference
			// values in either game or engine settings, so we'll keep both.
			GameIni = ConfigCache.ReadHierarchy(ConfigHierarchyType.Game, inProjectDir, Platform, CustomConfig);
			EngineIni = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, inProjectDir, Platform, CustomConfig);
			TargetName = inTargetName;

			name = GetIdentityPackageName();
			version = GetIdentityVersionNumber();
			architecture = DefaultArchitecture;
			resourceId = "";
			publisher = GetIdentityPublisherName();
		}

		/// <summary>
		/// Returns the package full name for the given project
		/// </summary>
		public static string GetPackageFullNameFromProject(UnrealTargetPlatform inPlatform, ILogger logger, DirectoryReference inProjectDir, string? inTargetName, string inCustomConfig)
		{
			GDKGameConfigGenerator manifestGenerator = GDKGameConfigGeneratorFactory.CreateGenerator(inPlatform, logger);
			manifestGenerator.CustomConfig = inCustomConfig;

			manifestGenerator.GetManifestElementsForProject(inProjectDir, inTargetName, out string name, out string? version, out string architecture, out string resourceId, out string publisher);

			return String.Format("{0}_{1}_{2}_{3}_{4}",
				name,
				version,
				architecture,
				resourceId,
				GDKGameConfigInfo.EncodePublisherNameForPackageName(publisher)
				);
		}

		/// <summary>
		/// Returns the package family name for the given project
		/// </summary>
		public static string GetPackageFamilyNameFromProject(UnrealTargetPlatform inPlatform, ILogger logger, DirectoryReference inProjectDir, string? inTargetName, string inCustomConfig)
		{
			GDKGameConfigGenerator manifestGenerator = GDKGameConfigGeneratorFactory.CreateGenerator(inPlatform, logger);
			manifestGenerator.CustomConfig = inCustomConfig;

			manifestGenerator.GetManifestElementsForProject(inProjectDir, inTargetName, out string name, out _, out _, out _, out string publisher);

			return String.Format("{0}_{1}",
				name,
				GDKGameConfigInfo.EncodePublisherNameForPackageName(publisher)
				);
		}

		/// <summary>
		/// Returns the AUMID for the given project and configuration
		/// </summary>
		public static string GetAUMIDFromProject(UnrealTargetPlatform inPlatform, ILogger logger, DirectoryReference inProjectDir, UnrealTargetConfiguration inTargetConfig, UnrealArch? inArchitecture, string? inTargetName, string inCustomConfig)
		{
			GDKGameConfigGenerator manifestGenerator = GDKGameConfigGeneratorFactory.CreateGenerator(inPlatform, logger);
			manifestGenerator.CustomConfig = inCustomConfig;

			manifestGenerator.GetManifestElementsForProject(inProjectDir, inTargetName, out string name, out _, out _, out _, out string publisher);

			string appId = manifestGenerator.GetAppId(inTargetConfig, inArchitecture);

			return $"{name}_{GDKGameConfigInfo.EncodePublisherNameForPackageName(publisher)}!{appId}";
		}

		#endregion
	}

	internal partial struct GDKGameConfigGeneratorFactory
	{
		private static readonly Dictionary<UnrealTargetPlatform, Type> s_platformGenerators = [];

		/// <summary>
		/// Get the manifest generator for the given platform
		/// </summary>
		public static GDKGameConfigGenerator CreateGenerator(UnrealTargetPlatform platform, ILogger? logger)
		{
			if (!s_platformGenerators.TryGetValue(platform, out Type? generatorType) || generatorType == null)
			{
				throw new BuildException($"Platform {platform} does not support GDK manifest generation");
			}

			GDKGameConfigGenerator? generator = (GDKGameConfigGenerator?)Activator.CreateInstance(generatorType, logger);
			if (generator == null)
			{
				throw new BuildException($"Could not instantiate the GDK manifest generator for {platform}");
			}

			return generator!;
		}

		private static Type RegisterGenerator(UnrealTargetPlatform platform, Type generatorType)
		{
			if (!generatorType.IsSubclassOf(typeof(GDKGameConfigGenerator)))
			{
				throw new BuildException($"{generatorType} is not a GDKGameConfigGenerator");
			}

			s_platformGenerators.Add(platform, generatorType);
			return generatorType;
		}
	}

	/// <summary>
	/// ToolMode to create a MicrosoftGame.config for a single executable pair
	/// </summary>
	internal class GDKGameConfigGeneratorMode : IToolMode<GDKGameConfigGeneratorMode>
	{
		public static string Name => "GDKGameConfigGenerator";
		public static ToolModeOptions Options => ToolModeOptions.BuildPlatforms;

#pragma warning disable IDE0044 // Make field readonly - these private fields are set by the command line.
		[CommandLine("-Executable", Required = false)]
		string? _executable = null;

		[CommandLine("-Configuration", Required = false)]
		UnrealTargetConfiguration? _configuration = null;

		[CommandLine("-Architecture", Required = false)]
		UnrealArch? _architecture = null;

		[CommandLine("-Project", Required = false)]
		FileReference? _projectFile = null;

		[CommandLine("-Platform", Required = true)]
		UnrealTargetPlatform? _platform = null;

		[CommandLine("-Target", Required = true)]
		string? _targetName = null;

		[CommandLine("-CustomConfig", Required = false)]
		string _customConfig = "";

		[CommandLine("-OutputDirectory", Required = true)]
		DirectoryReference? _outputDirectory = null;
#pragma warning restore IDE0044

		/// <inheritdoc/>
		public Task<int> ExecuteAsync(CommandLineArguments arguments, ILogger logger)
		{
			arguments.ApplyTo(this);
			arguments.CheckAllArgumentsUsed();

			List<AppXManifestExecutable> executables;
			if (_executable == null || _configuration == null)
			{
				executables = [];
			}
			else
			{
				executables = [ new (_configuration!.Value, _executable!, _architecture ) ];
			}

			GDKGameConfigGenerator.Create((UnrealTargetPlatform)_platform!, logger, _outputDirectory!, _targetName, _projectFile, executables, customConfig: _customConfig);

			return Task.FromResult(0);
		}

		/// <summary>
		/// Helper function to create an action that will run this ToolMode
		/// </summary>
		public static Action CreateAction(TargetMakefileBuilder makefileBuilder, UnrealTargetPlatform platform, DirectoryReference outputDirectory, string targetName, FileReference? projectFile, UnrealTargetConfiguration? configuration = null, string? executableFileName = null, UnrealArch? architecture = null, string customConfig = "")
		{
			Action genAction = makefileBuilder.CreateAction(ActionType.PostBuildStep);
			genAction.CommandPath = Unreal.DotnetPath;
			genAction.CommandArguments = $"\"{Unreal.UnrealBuildToolDllPath}\" -Mode=GDKGameConfigGenerator -Platform={platform} -Target={targetName} -OutputDirectory=\"{outputDirectory}\"";
			genAction.WorkingDirectory = Unreal.EngineSourceDirectory;
			genAction.ProducedItems.Add(FileItem.GetItemByFileReference(FileReference.Combine(outputDirectory, "MicrosoftGame.config")));
			genAction.ProducedItems.Add(FileItem.GetItemByFileReference(FileReference.Combine(outputDirectory, "resources.pri")));
			genAction.DeleteItems.UnionWith(genAction.ProducedItems);
			genAction.CanExecuteRemotely = false;

			if (configuration != null && executableFileName != null)
			{
				genAction.CommandArguments += $" -Executable =\"{executableFileName}\" -Configuration={configuration}";
			}

			if (architecture != null)
			{
				genAction.CommandArguments += $" -Architecture={architecture}";
			}

			if (!String.IsNullOrEmpty(customConfig))
			{
				genAction.CommandArguments += $" -CustomConfig={customConfig}";
			}

			if (projectFile != null)
			{
				genAction.CommandArguments += $" -Project=\"{projectFile}\"";
			}

			makefileBuilder.AddOutputFiles(genAction.ProducedItems);

			return genAction;
		}
	}
}
