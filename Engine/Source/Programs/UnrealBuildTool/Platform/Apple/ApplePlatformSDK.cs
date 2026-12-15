// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Diagnostics;
using System.Runtime.Versioning;
using System.Text.RegularExpressions;
using EpicGames.Core;
using Microsoft.Extensions.Logging;
using Microsoft.Win32;
using UnrealBuildBase;

namespace UnrealBuildTool
{
	internal partial class ApplePlatformSDK : UEBuildPlatformSDK
	{
		public ApplePlatformSDK(ILogger logger)
			: base(logger)
		{
		}

		internal static readonly Lazy<DirectoryReference?> s_developerDir = new(() => GetDeveloperDir());

		// this shouldn't get called if there's no SDK installed
		public static DirectoryReference DeveloperDir => s_developerDir.Value!;

		// the version of Xcode that is installed, not any of the SDKs inside
		public static Lazy<string?> InstalledXcodeVersion { get; } = new(() => GetInstalledXcodeVersion());

		public static DirectoryReference GetToolchainDirectory()
		{
			return DirectoryReference.Combine(DeveloperDir, "Toolchains/XcodeDefault.xctoolchain/usr/bin");
		}

		public static DirectoryReference GetPlatformSDKDirectory(string appleOSName)
		{
			return DirectoryReference.Combine(DeveloperDir, $"Platforms/{appleOSName}.platform/Developer/SDKs/{appleOSName}.sdk");
		}

		/// <summary>
		/// Gets the Developer directory for an Xcode platform
		/// </summary>
		public static DirectoryReference GetPlatformDeveloperDirectory(string appleOSName)
		{
			return DirectoryReference.Combine(DeveloperDir, $"Platforms/{appleOSName}.platform/Developer");
		}

		public static string? GetPlatformSDKVersion(string appleOSName)
		{
			return GetVersionFromSDKDir(appleOSName);
		}

		public static float GetPlatformSDKVersionFloat(string appleOSName)
		{
			return Single.Parse(GetPlatformSDKVersion(appleOSName) ?? "0.0", System.Globalization.CultureInfo.InvariantCulture);
		}

		/// <summary>
		/// Get the default deployment target version for the given target type. This will be put into the .plist file for runtime check
		/// Will be in the format A.B.C
		/// </summary>
		/// <param name="type"></param>
		/// <returns></returns>
		public string GetDeploymentTargetVersion(TargetType type)
		{
			string? deploymentTarget = null;
			if (type == TargetType.Editor || type == TargetType.Program)
			{
				deploymentTarget = GetVersionFromConfig("EditorDeploymentTarget");
			}

			deploymentTarget ??= GetRequiredVersionFromConfig("DeploymentTarget");

			return deploymentTarget;
		}

		/// <summary>
		/// Get the default build target version for the given target type. This will be passed to clang when compiling/linking
		/// Will be in the format AA.BB
		/// </summary>
		/// <param name="type"></param>
		/// <returns></returns>
		public string GetBuildTargetVersion(TargetType type)
		{
			string? deploymentTarget = null;
			if (type == TargetType.Editor || type == TargetType.Program)
			{
				deploymentTarget = GetVersionFromConfig("EditorBuildTarget");
			}

			deploymentTarget ??= GetRequiredVersionFromConfig("BuildTarget");

			return deploymentTarget;
		}

		// 8 bits per component, with high getting extra from high 32
		[GeneratedRegex(@"^(\d+).(\d+)(.(\d+))?(.(\d+))?(.(\d+))?$")]
		private static partial Regex VersionToIntRegex();

		public override bool TryConvertVersionToInt(string? stringValue, out ulong outValue, string? hint)
		{
			outValue = 0;

			if (stringValue == null)
			{
				return false;
			}

			Match result = VersionToIntRegex().Match(stringValue);
			if (result.Success)
			{
				outValue = UInt64.Parse(result.Groups[1].Value) << 24 | UInt64.Parse(result.Groups[2].Value) << 16;
				if (result.Groups[4].Success)
				{
					outValue |= UInt64.Parse(result.Groups[4].Value) << 8;
				}
				if (result.Groups[6].Success)
				{
					outValue |= UInt64.Parse(result.Groups[6].Value) << 0;
				}
				return true;
			}

			return false;
		}
		
		protected override string? GetInstalledSDKVersion()
		{
			return InstalledXcodeVersion.Value;
		}

		private static string? GetInstalledXcodeVersion()
		{
			// get Xcode version on Mac
			if (OperatingSystem.IsMacOS())
			{
				if (s_developerDir.Value == null)
				{
					return null;
				}
				FileReference plist = FileReference.Combine(DeveloperDir.ParentDirectory!, "Info.plist");
				// Find out the version number in Xcode.app/Contents/Info.plist
				int exitCode;
				string output = Utils.RunLocalProcessAndReturnStdOut("/bin/sh",
						$"-c 'plutil -extract CFBundleShortVersionString raw {plist}'", out exitCode);
				if (exitCode == 0)
				{
					return output;
				}
				return null;
			}

			if (OperatingSystem.IsWindows())
			{
				// otherwise, get iTunes "Version"
				string? dllPath =
					Registry.GetValue(
						"HKEY_LOCAL_MACHINE\\SOFTWARE\\Wow6432Node\\Apple Inc.\\Apple Mobile Device Support\\Shared",
						"iTunesMobileDeviceDLL", null) as string;
				if (String.IsNullOrEmpty(dllPath) || !File.Exists(dllPath))
				{
					dllPath = Registry.GetValue(
						"HKEY_LOCAL_MACHINE\\SOFTWARE\\Wow6432Node\\Apple Inc.\\Apple Mobile Device Support\\Shared",
						"MobileDeviceDLL", null) as string;
					if (String.IsNullOrEmpty(dllPath) || !File.Exists(dllPath))
					{
						// iTunes >= 12.7 doesn't have a key specifying the 32-bit DLL but it does have a ASMapiInterfaceDLL key and MobileDevice.dll is in usually in the same directory
						dllPath = Registry.GetValue(
							"HKEY_LOCAL_MACHINE\\SOFTWARE\\Wow6432Node\\Apple Inc.\\Apple Mobile Device Support\\Shared",
							"ASMapiInterfaceDLL", null) as string;
						dllPath = String.IsNullOrEmpty(dllPath)
							? null
							: String.Concat(dllPath.AsSpan(0, dllPath.LastIndexOf('\\') + 1), "MobileDevice.dll");

						if (String.IsNullOrEmpty(dllPath) || !File.Exists(dllPath))
						{
							dllPath = FindWindowsStoreITunesDLL();
						}
					}
				}

				if (!String.IsNullOrEmpty(dllPath) && File.Exists(dllPath))
				{
					string? dllVersion = FileVersionInfo.GetVersionInfo(dllPath).FileVersion;
					// Only return the DLL version as the SDK version if we can correctly parse it
					ApplePlatformSDK? sdk = UEBuildPlatformSDK.GetSDKForPlatformOrMakeTemp<ApplePlatformSDK>("Mac");
					if (sdk != null && sdk.TryConvertVersionToInt(dllVersion, out _, null))
					{
						return dllVersion;
					}
				}
			}

			return null;
		}

		[SupportedOSPlatform("windows")]
		private static string? FindWindowsStoreITunesDLL()
		{
			string? installPath = null;

			string packagesKeyName = "Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppModel\\PackageRepository\\Packages";

			RegistryKey? packagesKey = Registry.LocalMachine.OpenSubKey(packagesKeyName);
			if (packagesKey != null)
			{
				string[] packageSubKeyNames = packagesKey.GetSubKeyNames();

				foreach (string packageSubKeyName in packageSubKeyNames)
				{
					if (packageSubKeyName.Contains("AppleInc.iTunes", StringComparison.Ordinal) &&
						(packageSubKeyName.Contains("_x64", StringComparison.Ordinal) || packageSubKeyName.Contains("_x86", StringComparison.Ordinal)))
					{
						string fullPackageSubKeyName = packagesKeyName + "\\" + packageSubKeyName;

						RegistryKey? iTunesKey = Registry.LocalMachine.OpenSubKey(fullPackageSubKeyName);
						if (iTunesKey != null)
						{
							object? value = iTunesKey.GetValue("Path");
							if (value != null)
							{
								installPath = (string)value + "\\AMDS32\\MobileDevice.dll";
							}
							break;
						}
					}
				}
			}

			return installPath;
		}

		private static DirectoryReference? GetDeveloperDir()
		{
			int exitCode;
			// xcode-select -p gives the currently selected Xcode location (xcodebuild -version may fail if Xcode.app is broken)
			// Example output: /Applications/Xcode.app/Contents/Developer
			string output = Utils.RunLocalProcessAndReturnStdOut("/bin/sh", "-c 'xcode-select -p'", out exitCode);

			if (exitCode == 0)
			{
				return new DirectoryReference(output);
			}

			return null;
		}

		private static string? GetVersionFromSDKDir(string appleOSName)
		{
			string? platformSDKVersion = null;
			try
			{
				// loop over the subdirs and parse out the version
				int maxSDKVersionMajor = 0;
				int maxSDKVersionMinor = 0;
				string? maxSDKVersionString = null;
				foreach (DirectoryReference subDir in DirectoryReference.EnumerateDirectories(GetPlatformSDKDirectory(appleOSName).ParentDirectory!))
				{
					string subDirName = Path.GetFileNameWithoutExtension(subDir.GetDirectoryName());
					if (subDirName.StartsWith(appleOSName, StringComparison.Ordinal))
					{
						// get the SDK version from the directory name
						string sdkString = subDirName.Replace(appleOSName, "", StringComparison.Ordinal);
						int major = 0;
						int minor = 0;

						// parse it into whole and fractional parts (since 10.10 > 10.9 in versions, but not in math)
						try
						{
							string[] tokens = sdkString.Split(".".ToCharArray());
							if (tokens.Length == 2)
							{
								major = Int32.Parse(tokens[0]);
								minor = Int32.Parse(tokens[1]);
							}
						}
						catch (Exception)
						{
							// weirdly formatted SDKs
							continue;
						}

						// update largest SDK version number
						if (major > maxSDKVersionMajor || (major == maxSDKVersionMajor && minor > maxSDKVersionMinor))
						{
							maxSDKVersionString = sdkString;
							maxSDKVersionMajor = major;
							maxSDKVersionMinor = minor;
						}
					}
				}

				// use the largest version
				if (maxSDKVersionString != null)
				{
					platformSDKVersion = maxSDKVersionString;
				}
			}
			catch (Exception)
			{
				return null;
			}

			return platformSDKVersion;
		}

		protected override SDKStatus HasRequiredManualSDKInternal()
		{
			SDKStatus status = base.HasRequiredManualSDKInternal();

			// iTunes is technically only need to deploy to and run on connected devices.
			// This code removes requirement for Windows builders to have Xcode installed.
			if (status == SDKStatus.Invalid && !OperatingSystem.IsMacOS() && Unreal.IsBuildMachine())
			{
				status = SDKStatus.Valid;
			}
			return status;
		}
	}
}