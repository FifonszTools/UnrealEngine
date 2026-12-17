// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using AutomationTool;
using UnrealBuildTool;

namespace Gauntlet
{
	/// <summary>
	/// Reads the installed package's last update time on the client's Android device for the Launch On wrong-build guard, from adb
	/// shell dumpsys package (the same lastUpdateTime TargetDeviceAndroid compares when it copies an apk). Fails closed: a failed,
	/// missing, ambiguous or garbled answer raises <see cref="LaunchOnException"/>. Device output is never put in a message.
	/// </summary>
	internal sealed class AndroidLaunchOnPackageUpdateTime : ILaunchOnPackageUpdateTime
	{
		/// <summary>dumpsys package answers in seconds; caps a wedged device instead of the 15-minute default (TargetDeviceAndroid.cs RunAdbDeviceCommand)</summary>
		private const int AdbTimeoutSeconds = 120;

		/// <summary>The key dumpsys package prints the update time under, one line per package entry</summary>
		internal const string LastUpdateTimeKey = "lastUpdateTime=";

		/// <summary>The time as dumpsys package prints it, e.g. 2026-12-10 09:58:44</summary>
		private static readonly Regex UpdateTimePattern = new Regex(@"^\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}$", RegexOptions.CultureInvariant);

		/// <summary>A plain Android package name: letters, digits and underscores in dot-separated segments</summary>
		private static readonly Regex PackageNamePattern = new Regex(@"^[A-Za-z0-9_]+(?:\.[A-Za-z0-9_]+)*$", RegexOptions.CultureInvariant);

		/// <summary>True for Android only</summary>
		public bool CanSupportPlatform(UnrealTargetPlatform Platform) => Platform == UnrealTargetPlatform.Android;

		/// <summary>
		/// The package's last update time on the device of ClientInstall, e.g. 2026-12-10 09:58:44. Raises <see cref="LaunchOnException"/>
		/// when ClientInstall is not an Android install or the time can't be read.
		/// </summary>
		public string ReadPackageUpdateTime(IAppInstall ClientInstall)
		{
			if (ClientInstall is not AndroidAppInstall Install)
			{
				throw new LaunchOnException(ClientInstall == null
					? "The package update time can't be read: there is no client install"
					: $"The package update time can't be read: the client install is not an Android install ({ClientInstall.GetType().Name})");
			}

			string PackageName = Install.AndroidPackageName ?? "";
			if (!IsPackageName(PackageName))
			{
				// The name goes into a device shell command
				throw new LaunchOnException($"The package update time can't be read: '{PackageName}' is not an Android package name");
			}

			IProcessResult Result;
			try
			{
				Result = Install.AndroidDevice.RunAdbDeviceCommand($"shell dumpsys package {PackageName}", TimeoutSec: AdbTimeoutSeconds);
			}
			catch (Exception Ex) when (Ex is not LaunchOnException && Ex is not OperationCanceledException)
			{
				// The type only: an adb error message can carry the device's serial
				throw new LaunchOnException($"The update time of {PackageName} could not be read: adb dumpsys package raised {Ex.GetType().Name}");
			}

			return ParseLastUpdateTime(PackageName, Result.ExitCode, Result.Output);
		}

		/// <summary>True when Name is a plain Android package name, safe to put in a device shell command</summary>
		internal static bool IsPackageName(string Name)
		{
			return !string.IsNullOrEmpty(Name) && PackageNamePattern.IsMatch(Name);
		}

		/// <summary>
		/// The last update time in the output of adb shell dumpsys package PackageName. Raises <see cref="LaunchOnException"/> when adb
		/// failed (non-zero exit), when there is no lastUpdateTime line, when two lines disagree (which entry is the installed package
		/// can't be told), or when a time is not yyyy-MM-dd HH:mm:ss. The output is device output, so messages leave it out.
		/// </summary>
		internal static string ParseLastUpdateTime(string PackageName, int ExitCode, string Output)
		{
			if (ExitCode != 0)
			{
				throw new LaunchOnException($"The update time of {PackageName} could not be read: adb dumpsys package failed (exit code {ExitCode})");
			}

			List<string> Times = (Output ?? "").Split('\n')
				.Select(Line => Line.Trim())
				.Where(Line => Line.StartsWith(LastUpdateTimeKey, StringComparison.Ordinal))
				.Select(Line => Line.Substring(LastUpdateTimeKey.Length))
				.ToList();

			if (Times.Count == 0)
			{
				throw new LaunchOnException($"The update time of {PackageName} could not be read: dumpsys package printed no {LastUpdateTimeKey} line (is the package installed?)");
			}

			if (Times.Any(Time => !UpdateTimePattern.IsMatch(Time)))
			{
				throw new LaunchOnException($"The update time of {PackageName} could not be read: dumpsys package printed a {LastUpdateTimeKey} line that is not yyyy-MM-dd HH:mm:ss");
			}

			List<string> Distinct = Times.Distinct(StringComparer.Ordinal).ToList();
			if (Distinct.Count > 1)
			{
				throw new LaunchOnException($"The update time of {PackageName} could not be read: dumpsys package printed {Distinct.Count} different update times ({string.Join(", ", Distinct)})");
			}

			return Distinct[0];
		}
	}

	/// <summary>
	/// The raw id of the client's reserved Android device for the Launch On hand-off: the adb serial (TargetDeviceAndroid.DeviceName,
	/// e.g. host:port for a network device), not the device's Name, which replaces ':' with '_'. Fails closed when the device is not an
	/// Android device or has no serial. The id is never put in a message.
	/// </summary>
	internal sealed class AndroidLaunchOnDeviceId : ILaunchOnDeviceIdSource
	{
		/// <summary>True for Android only</summary>
		public bool CanSupportPlatform(UnrealTargetPlatform Platform) => Platform == UnrealTargetPlatform.Android;

		/// <summary>
		/// The device's adb serial, verbatim. Raises <see cref="LaunchOnException"/> when Device is not an Android device or has no
		/// serial.
		/// </summary>
		public string ReadDeviceId(ITargetDevice Device)
		{
			if (Device is not TargetDeviceAndroid AndroidDevice)
			{
				throw new LaunchOnException(Device == null
					? "The reserved device's id can't be read: there is no device"
					: $"The reserved device's id can't be read: the device is not an Android device ({Device.GetType().Name})");
			}
			return FromSerial(AndroidDevice.DeviceName);
		}

		/// <summary>The serial, verbatim. Raises <see cref="LaunchOnException"/> when it is empty.</summary>
		internal static string FromSerial(string Serial)
		{
			if (string.IsNullOrWhiteSpace(Serial))
			{
				throw new LaunchOnException("The reserved device's id can't be read: the Android device has no adb serial");
			}
			return Serial;
		}
	}

	/// <summary>
	/// Forwards the device's Zen port to the host (adb reverse tcp:8558 tcp:8558), so a client cooked with -zenstore reaches the editor
	/// host's Zen server at [::1]:8558, the first address ue.projectstore lists. adb replaces a reverse that already exists, so Open is
	/// safe when the editor made one. The Zen streaming perf tests rely on the same forward (AutomatedPerfTestNode.cs leaves ZenStoreHost
	/// empty on Android). Device output and the serial are never put in a message.
	/// </summary>
	internal sealed class AndroidLaunchOnHostConnection : ILaunchOnHostConnection
	{
		/// <summary>adb reverse answers at once; caps a wedged device instead of the 15-minute default (TargetDeviceAndroid.cs RunAdbDeviceCommand)</summary>
		private const int AdbTimeoutSeconds = 120;

		/// <summary>The Zen server's default port, the HostPort the editor writes to ue.projectstore</summary>
		internal const int ZenPort = 8558;

		/// <summary>True for Android only</summary>
		public bool CanSupportPlatform(UnrealTargetPlatform Platform) => Platform == UnrealTargetPlatform.Android;

		/// <summary>
		/// Adds the reverse on the device of ClientInstall. Raises <see cref="LaunchOnException"/> when ClientInstall is not an Android
		/// install or adb fails.
		/// </summary>
		public void Open(IAppInstall ClientInstall)
		{
			if (ClientInstall is not AndroidAppInstall Install || Install.AndroidDevice == null)
			{
				throw new LaunchOnException(ClientInstall == null
					? "The device's Zen port can't be forwarded to the host: there is no client install"
					: $"The device's Zen port can't be forwarded to the host: the client install is not an Android install ({ClientInstall.GetType().Name})");
			}

			IProcessResult Result;
			try
			{
				Result = Install.AndroidDevice.RunAdbDeviceCommand(ReverseArguments(ZenPort), bPauseErrorParsing: true, TimeoutSec: AdbTimeoutSeconds);
			}
			catch (Exception Ex) when (Ex is not LaunchOnException && Ex is not OperationCanceledException)
			{
				// The type only: an adb error message can carry the device's serial
				throw new LaunchOnException($"The device's Zen port could not be forwarded to the host: adb reverse raised {Ex.GetType().Name}");
			}

			if (Result == null || Result.ExitCode != 0)
			{
				throw new LaunchOnException($"The device's Zen port could not be forwarded to the host: adb reverse exited with {(Result == null ? "no result" : Result.ExitCode.ToString())}");
			}
			Log.Info("Forwarded the device's port {Port} to the host's Zen server (adb reverse)", ZenPort);
		}

		/// <summary>Removes the reverse; a failure is logged, never raised</summary>
		public void Close(IAppInstall ClientInstall)
		{
			if (ClientInstall is not AndroidAppInstall Install || Install.AndroidDevice == null)
			{
				return;
			}

			try
			{
				Install.AndroidDevice.RunAdbDeviceCommand(RemoveReverseArguments(ZenPort), bPauseErrorParsing: true, TimeoutSec: AdbTimeoutSeconds);
			}
			catch (Exception Ex)
			{
				Log.Info("The device's Zen port forward could not be removed: adb reverse --remove raised {Type}", Ex.GetType().Name);
			}
		}

		/// <summary>The adb arguments that forward Port on the device to Port on the host</summary>
		internal static string ReverseArguments(int Port) => $"reverse tcp:{Port} tcp:{Port}";

		/// <summary>The adb arguments that remove that forward</summary>
		internal static string RemoveReverseArguments(int Port) => $"reverse --remove tcp:{Port}";
	}

	/// <summary>
	/// Launch On's command line for an Android client: the UECommandLine.txt UAT stages for Android (AndroidPlatform.Automation.cs)
	/// in the project's StagedBuilds/Android directory, or Android_&lt;flavor&gt; when the build has a texture flavor
	/// </summary>
	internal sealed class AndroidLaunchOnCommandLineSource : ILaunchOnCommandLineSource
	{
		/// <summary>True for Android only</summary>
		public bool CanSupportPlatform(UnrealTargetPlatform Platform) => Platform == UnrealTargetPlatform.Android;

		/// <summary>The command line staged for Android during this run; raises <see cref="LaunchOnException"/> when there is none</summary>
		public string ReadStagedCommandLine(string ProjectDirectory, DateTime NotBeforeUtc)
		{
			return LaunchOnStagedCommandLine.ReadNewest(LaunchOnStagedCommandLine.GetStagedBuildsDirectory(ProjectDirectory), IsStageDirectory, NotBeforeUtc);
		}

		/// <summary>True for Android and Android_&lt;flavor&gt;, not for other platforms whose names start the same way</summary>
		internal static bool IsStageDirectory(string DirectoryName)
		{
			return string.Equals(DirectoryName, "Android", StringComparison.OrdinalIgnoreCase)
				|| (DirectoryName ?? "").StartsWith("Android_", StringComparison.OrdinalIgnoreCase);
		}
	}
}
