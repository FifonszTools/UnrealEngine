// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using UnrealBuildTool;

namespace Gauntlet
{
	/// <summary>
	/// What the wrong-build guard looks at, gathered by the test
	/// </summary>
	public sealed class LaunchOnBuildEvidence
	{
		/// <summary>The package's last update time on the device before Launch On, as the device reports it</summary>
		public string LastUpdateBefore { get; set; } = "";

		/// <summary>The package's last update time on the device after Launch On</summary>
		public string LastUpdateAfter { get; set; } = "";

		/// <summary>
		/// The package's last update time on the device after the client launch; a launch that installs again (a reinstall over Launch
		/// On's package) changes it
		/// </summary>
		public string LastUpdateAfterLaunch { get; set; } = "";

		/// <summary>The client's log</summary>
		public string ClientLog { get; set; } = "";

		/// <summary>The run id Gauntlet added to the client's command line</summary>
		public string RunId { get; set; } = "";
	}

	/// <summary>
	/// Rules that tell whether the client ran the build Launch On deployed rather than the build installed at session start: the package
	/// was updated (the update time, not the version code, which a reinstall can keep) and not updated again by the client launch, the
	/// client read the staged host settings and reached the editor's Zen server, and it echoed this run's id (so the log is from this
	/// session's launch).
	/// </summary>
	public static class LaunchOnBuildGuard
	{
		/// <summary>Logged by the game when it reaches the editor's Zen server</summary>
		public const string ZenConnectedLine = "Zen store connection established to";

		/// <summary>Logged by the game when it reads the host settings Launch On staged</summary>
		public const string ProjectStoreLine = "Using settings from ue.projectstore";

		/// <summary>
		/// Why the client did not run Launch On's build, one reason per broken rule; empty when every rule holds. The test reports any
		/// reason as a failure.
		/// </summary>
		public static IReadOnlyList<string> Evaluate(LaunchOnBuildEvidence Evidence)
		{
			if (Evidence == null)
			{
				throw new ArgumentNullException(nameof(Evidence));
			}

			List<string> Reasons = new List<string>();
			string Before = Evidence.LastUpdateBefore?.Trim() ?? "";
			string After = Evidence.LastUpdateAfter?.Trim() ?? "";
			string Log = Evidence.ClientLog ?? "";

			if (Before.Length == 0 || After.Length == 0)
			{
				Reasons.Add($"Package update time could not be read (before: '{Before}', after: '{After}')");
			}
			else if (Before == After)
			{
				Reasons.Add($"Package was not updated by Launch On (last update {After} before and after)");
			}

			string AfterLaunch = Evidence.LastUpdateAfterLaunch?.Trim() ?? "";
			if (AfterLaunch.Length == 0)
			{
				Reasons.Add("Package update time could not be read after the client launch, so a reinstall by the launch can't be ruled out");
			}
			else if (After.Length > 0 && AfterLaunch != After)
			{
				Reasons.Add($"Package was updated again by the client launch (last update {After} after Launch On, {AfterLaunch} after the launch): the client ran a reinstalled build, not Launch On's");
			}

			if (!Log.Contains(ZenConnectedLine, StringComparison.Ordinal))
			{
				Reasons.Add($"Client log has no '{ZenConnectedLine}': the client did not reach the editor's Zen server");
			}

			if (!Log.Contains(ProjectStoreLine, StringComparison.Ordinal))
			{
				Reasons.Add($"Client log has no '{ProjectStoreLine}': the client did not read the settings Launch On staged");
			}

			string RunId = Evidence.RunId?.Trim() ?? "";
			string RunIdArgument = $"-{LaunchOnCommandLine.RunIdSwitch}={RunId}";
			if (RunId.Length == 0)
			{
				Reasons.Add("No run id was given, so the client's command line can't be matched to this run");
			}
			else if (!Regex.IsMatch(Log, Regex.Escape(RunIdArgument) + @"(?![\w-])", RegexOptions.IgnoreCase))
			{
				Reasons.Add($"Client log does not echo {RunIdArgument}: the client did not run with this run's command line");
			}

			return Reasons;
		}
	}

	/// <summary>
	/// Reads the package's last update time on the client's device, for the wrong-build guard. One implementation per platform, in that
	/// platform's Gauntlet folder, found by reflection and chosen with <see cref="LaunchOnPackageUpdateTimes.Select"/>. Implementations
	/// need a public parameterless constructor, otherwise discovery skips them. They bound their own device calls, raise
	/// <see cref="LaunchOnException"/> when they can't read, and never report or log a failure themselves.
	/// </summary>
	public interface ILaunchOnPackageUpdateTime
	{
		/// <summary>True if this reader reads update times on devices of the given platform</summary>
		bool CanSupportPlatform(UnrealTargetPlatform Platform);

		/// <summary>The package's last update time on the device of ClientInstall, verbatim as the device reports it</summary>
		string ReadPackageUpdateTime(IAppInstall ClientInstall);
	}

	/// <summary>
	/// The default for a platform with no reader of its own. It fails closed: the read raises, so the test stops before Launch On
	/// instead of judging a client whose build it can't tell apart from the installed one.
	/// </summary>
	public sealed class NoLaunchOnPackageUpdateTime : ILaunchOnPackageUpdateTime
	{
		/// <summary>The one instance; it holds no state</summary>
		public static readonly NoLaunchOnPackageUpdateTime Instance = new NoLaunchOnPackageUpdateTime();

		private NoLaunchOnPackageUpdateTime()
		{
		}

		/// <summary>Supports every platform, as the fallback</summary>
		public bool CanSupportPlatform(UnrealTargetPlatform Platform) => true;

		/// <summary>Raises <see cref="LaunchOnException"/>: nothing reads the update time on this platform</summary>
		public string ReadPackageUpdateTime(IAppInstall ClientInstall)
		{
			string Platform = ClientInstall?.Device?.Platform?.ToString() ?? "this platform";
			throw new LaunchOnException($"There is no package update time reader for {Platform}, so the wrong-build guard can't run");
		}
	}

	/// <summary>
	/// Discovery and selection of package update time readers
	/// </summary>
	public static class LaunchOnPackageUpdateTimes
	{
		/// <summary>
		/// A new instance of every reader compiled into the Gauntlet assembly (the engine's and the platform folders'). The default has
		/// no public constructor, so it is never among them.
		/// </summary>
		public static IReadOnlyList<ILaunchOnPackageUpdateTime> FindAll()
		{
			return Utils.InterfaceHelpers.FindImplementations<ILaunchOnPackageUpdateTime>().ToList();
		}

		/// <summary>
		/// The reader for a platform: the one candidate that supports it, or <see cref="NoLaunchOnPackageUpdateTime"/> when none does.
		/// Raises <see cref="LaunchOnException"/> when more than one does.
		/// </summary>
		public static ILaunchOnPackageUpdateTime Select(IEnumerable<ILaunchOnPackageUpdateTime> Candidates, UnrealTargetPlatform Platform)
		{
			return LaunchOnPlatformComponents.Select(Candidates, Platform, (Reader, InPlatform) => Reader.CanSupportPlatform(InPlatform), NoLaunchOnPackageUpdateTime.Instance, "package update time reader");
		}
	}
}
