// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using EpicGames.Core;
using Microsoft.Extensions.Logging;
using UnrealBuildBase;

namespace UnrealBuildTool
{
	/// <summary>
	/// The Emscripten SDK. The emsdk root is WASM_EMSDK_ROOT, else EMSDK, else the AutoSDK folder
	/// $(UE_SDKS_ROOT)/Host(OS)/Wasm/(MainVersion) or its Emscripten subfolder; the installed version is
	/// upstream/emscripten/emscripten-version.txt, and the valid range is Config/Wasm_SDK.json.
	/// </summary>
	internal class WasmPlatformSDK : UEBuildPlatformSDK
	{
		public WasmPlatformSDK(ILogger logger)
			: base(logger)
		{
		}

		static string ExeSuffix => OperatingSystem.IsWindows() ? ".exe" : "";

		/// <summary>
		/// The AutoSDK subfolder that holds the emsdk when a setup hook sits beside it
		/// </summary>
		const string AutoSdkEmsdkSubfolder = "Emscripten";

		/// <summary>
		/// The emsdk folder (holds upstream/, node/, python/ and .emscripten)
		/// </summary>
		public static DirectoryReference GetEmsdkRoot()
		{
			string? root = Environment.GetEnvironmentVariable("WASM_EMSDK_ROOT");
			if (String.IsNullOrWhiteSpace(root))
			{
				root = Environment.GetEnvironmentVariable("EMSDK");
			}
			if (String.IsNullOrWhiteSpace(root))
			{
				root = GetAutoSdkEmsdkRoot();
			}
			return String.IsNullOrWhiteSpace(root)
				? DirectoryReference.Combine(Unreal.EngineDirectory, "Platforms", "Wasm", "NoEmsdk")
				: new DirectoryReference(root.Trim().Trim('"'));
		}

		/// <summary>
		/// The AutoSDK version folder for MainVersion, or null when UE_SDKS_ROOT is not set or Wasm is not enabled on this host
		/// </summary>
		static string? GetAutoSdkVersionDir()
		{
			WasmPlatformSDK? sdk = GetSDKForPlatform(UnrealTargetPlatform.Wasm.ToString()) as WasmPlatformSDK;
			if (sdk == null || !sdk.IsSdkAllowedOnHost || !TryGetHostPlatformAutoSDKDir(out DirectoryReference? hostDir))
			{
				return null;
			}
			return Path.Combine(hostDir.FullName, sdk.GetAutoSDKPlatformName(), sdk.GetAutoSDKDirectoryForMainVersion());
		}

		/// <summary>
		/// The emsdk in the AutoSDK version folder itself, else in its Emscripten subfolder, else null
		/// </summary>
		static string? GetAutoSdkEmsdkRoot()
		{
			string? versionDir = GetAutoSdkVersionDir();
			if (versionDir == null)
			{
				return null;
			}
			if (File.Exists(Path.Combine(versionDir, ".emscripten")))
			{
				return versionDir;
			}
			string subfolderDir = Path.Combine(versionDir, AutoSdkEmsdkSubfolder);
			return File.Exists(Path.Combine(subfolderDir, ".emscripten")) ? subfolderDir : null;
		}

		/// <summary>
		/// True when the emscripten cache (EM_CACHE, else upstream/emscripten/cache) has no installed sysroot. The cache is
		/// not part of AutoSDK, so it can be missing while the AutoSDK install record says installed.
		/// </summary>
		static bool AutoSdkSysrootMissing()
		{
			string? root = GetAutoSdkEmsdkRoot();
			if (root == null)
			{
				return false;
			}
			string? cacheDir = Environment.GetEnvironmentVariable("EM_CACHE");
			cacheDir = String.IsNullOrWhiteSpace(cacheDir) ? Path.Combine(root, "upstream", "emscripten", "cache") : cacheDir.Trim();
			return !File.Exists(Path.Combine(cacheDir, "sysroot_install.stamp"))
				|| !File.Exists(Path.Combine(cacheDir, "sysroot", "include", "emscripten", "emscripten.h"));
		}

		public static DirectoryReference GetEmscriptenDir() => DirectoryReference.Combine(GetEmsdkRoot(), "upstream", "emscripten");

		public static DirectoryReference GetLlvmBinDir() => DirectoryReference.Combine(GetEmsdkRoot(), "upstream", "bin");

		/// <summary>
		/// em++, as an executable launcher (emscripten 4.0.15 and later) or a batch file
		/// </summary>
		public static FileReference GetEmxx()
		{
			FileReference exe = FileReference.Combine(GetEmscriptenDir(), "em++" + ExeSuffix);
			return FileReference.Exists(exe) ? exe : FileReference.Combine(GetEmscriptenDir(), "em++.bat");
		}

		/// <summary>
		/// embuilder, as an executable launcher, a shell script or a batch file
		/// </summary>
		public static FileReference GetEmbuilder()
		{
			FileReference exe = FileReference.Combine(GetEmscriptenDir(), "embuilder" + ExeSuffix);
			return FileReference.Exists(exe) ? exe : FileReference.Combine(GetEmscriptenDir(), "embuilder.bat");
		}

		/// <summary>
		/// How to get the emsdk, for errors when it is missing
		/// </summary>
		public static string GetInstallHint()
		{
			string version = UEBuildPlatformSDK.GetSDKForPlatform(UnrealTargetPlatform.Wasm.ToString())?.GetMainVersion() ?? "(Wasm_SDK.json MainVersion)";
			return $"Wasm needs emscripten {version}. Run 'emsdk install {version}' and 'emsdk activate {version}', then set EMSDK or WASM_EMSDK_ROOT to that emsdk folder. Looked at: {GetEmsdkRoot()}";
		}

		/// <summary>
		/// The first subfolder of emsdk/node or emsdk/python (the emsdk installs one version of each)
		/// </summary>
		public static DirectoryReference? GetBundledToolDir(string kind)
		{
			DirectoryReference parent = DirectoryReference.Combine(GetEmsdkRoot(), kind);
			return DirectoryReference.Exists(parent) ? DirectoryReference.EnumerateDirectories(parent).FirstOrDefault() : null;
		}

		/// <summary>
		/// The emsdk's own Python
		/// </summary>
		public static FileReference? GetPythonExe()
		{
			DirectoryReference? bundled = GetBundledToolDir("python");
			if (bundled == null)
			{
				return null;
			}
			FileReference bundledExe = FileReference.Combine(bundled, "bin", "python3");
			return FileReference.Exists(bundledExe) ? bundledExe : FileReference.Combine(bundled, OperatingSystem.IsWindows() ? "python.exe" : "python");
		}

		/// <summary>
		/// The emsdk's own Node
		/// </summary>
		public static FileReference? GetNodeExe()
		{
			DirectoryReference? node = GetBundledToolDir("node");
			if (node == null)
			{
				return null;
			}
			FileReference nodeExe = FileReference.Combine(node, "bin", "node" + ExeSuffix);
			return FileReference.Exists(nodeExe) ? nodeExe : FileReference.Combine(node, "node" + ExeSuffix);
		}

		public static List<string> GetSystemIncludePaths() =>
		[
			DirectoryReference.Combine(GetEmscriptenDir(), "cache", "sysroot", "include").FullName
		];

		protected override string? GetInstalledSDKVersion()
		{
			FileReference versionFile = FileReference.Combine(GetEmscriptenDir(), "emscripten-version.txt");
			return FileReference.Exists(versionFile) ? FileReference.ReadAllText(versionFile).Trim().Trim('"') : null;
		}

		/// <inheritdoc/>
		public override bool TryConvertVersionToInt(string? stringValue, out ulong outValue, string? hint = null)
		{
			outValue = 0;
			if (String.IsNullOrWhiteSpace(stringValue))
			{
				return false;
			}
			string[] parts = stringValue.Trim().Trim('"').Split('.');
			if (parts.Length < 3)
			{
				return false;
			}
			ulong value = 0;
			foreach (string part in parts.Take(3))
			{
				if (!UInt64.TryParse(part, out ulong number))
				{
					return false;
				}
				value = value * 100 + number;
			}
			outValue = value;
			return true;
		}

		static bool IsEmsdkVariableSet() =>
			!String.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("WASM_EMSDK_ROOT"))
			|| !String.IsNullOrWhiteSpace(Environment.GetEnvironmentVariable("EMSDK"));

		bool? _useAutoSdkHook = null;

		/// <summary>
		/// True when the AutoSDK setup hook sets up the emsdk: the version folder has one and neither WASM_EMSDK_ROOT nor EMSDK
		/// is set. Decided once, before the AutoSDK flow sets them.
		/// </summary>
		bool UseAutoSdkHook()
		{
			if (_useAutoSdkHook == null)
			{
				// Left open while Wasm is not allowed on this host: AllowOnHostAndManageSDK can still allow it
				if (!IsSdkAllowedOnHost)
				{
					return false;
				}
				_useAutoSdkHook = !IsEmsdkVariableSet()
					&& GetAutoSdkVersionDir() is string versionDir
					&& File.Exists(Path.Combine(versionDir, OperatingSystem.IsWindows() ? "setup.bat" : "setup.sh"));
			}
			return _useAutoSdkHook.Value;
		}

		bool _checkedAutoSdkSysroot = false;

		protected override bool PlatformSupportsAutoSDKs()
		{
			if (!UseAutoSdkHook())
			{
				return false;
			}
			// Every compile fails without a sysroot, so drop the install record and the AutoSDK flow runs the hook again
			if (!_checkedAutoSdkSysroot)
			{
				_checkedAutoSdkSysroot = true;
				if (AutoSdkSysrootMissing())
				{
					Logger.LogInformation("Wasm: the emscripten cache has no sysroot; running the AutoSDK setup again");
					InvalidateCurrentlyInstalledAutoSDK();
				}
			}
			return true;
		}

		/// <summary>
		/// The setup hook only writes OutputEnvVars.txt and builds the emscripten cache; it needs no elevation
		/// </summary>
		protected override bool DoesHookRequireAdmin(SDKHookType hook) => false;

		protected override SDKStatus HasRequiredManualSDKInternal()
		{
			string? version = GetInstalledSDKVersion();
			GetValidVersionRange(out string? minVersion, out string? maxVersion);
			bool inRange = TryConvertVersionToInt(version, out ulong installed)
				&& (minVersion == null || (TryConvertVersionToInt(minVersion, out ulong min) && installed >= min))
				&& (maxVersion == null || (TryConvertVersionToInt(maxVersion, out ulong max) && installed <= max));
			if (!FileReference.Exists(GetEmxx()) || !inRange)
			{
				Logger.LogDebug("{Hint} (installed version: {Version})", GetInstallHint(), version ?? "none");
				return SDKStatus.Invalid;
			}

			// An AutoSDK emsdk without a setup hook: nothing builds its sysroot, and tools that read EMSDK (the CMake
			// toolchain) would not find it
			if (!IsEmsdkVariableSet() && !UseAutoSdkHook() && GetAutoSdkEmsdkRoot() is string autoSdkRoot)
			{
				if (AutoSdkSysrootMissing())
				{
					Logger.LogDebug("Wasm: the AutoSDK emsdk at {Root} has no sysroot in its emscripten cache", autoSdkRoot);
					return SDKStatus.Invalid;
				}
				Environment.SetEnvironmentVariable("EMSDK", autoSdkRoot);
			}
			return SDKStatus.Valid;
		}
	}
}
