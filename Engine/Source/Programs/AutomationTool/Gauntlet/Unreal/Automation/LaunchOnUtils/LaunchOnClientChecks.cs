// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using UE;
using UnrealBuildTool;

namespace Gauntlet
{
	/// <summary>
	/// The outcome of one client check: passed, or failed with the reason the test reports
	/// </summary>
	public sealed class LaunchOnCheckResult
	{
		/// <summary>True when the check passed</summary>
		public bool bPassed { get; }

		/// <summary>Why the check failed, with its evidence; empty when it passed</summary>
		public string Reason { get; }

		private LaunchOnCheckResult(bool bInPassed, string InReason)
		{
			bPassed = bInPassed;
			Reason = InReason;
		}

		/// <summary>A passed check</summary>
		public static LaunchOnCheckResult Pass()
		{
			return new LaunchOnCheckResult(true, "");
		}

		/// <summary>A failed check. Raises <see cref="ArgumentException"/> without a reason: a failure the report can't explain is not allowed.</summary>
		public static LaunchOnCheckResult Fail(string Reason)
		{
			if (string.IsNullOrWhiteSpace(Reason))
			{
				throw new ArgumentException("A failed check needs the reason the test reports", nameof(Reason));
			}
			return new LaunchOnCheckResult(false, Reason);
		}
	}

	/// <summary>
	/// What the client verdict looks at once the deferred client has exited, gathered by the test. The exit classification is the test
	/// node's own (UnrealTestNode.GetExitCodeAndReason), so the client is classified as any other role.
	/// </summary>
	public sealed class LaunchOnClientRun
	{
		/// <summary>The client's log</summary>
		public string ClientLog { get; set; } = "";

		/// <summary>Short name of the map the client must load, e.g. Lvl_FirstPerson; empty when any map load counts</summary>
		public string ExpectedMap { get; set; } = "";

		/// <summary>The node's classification of the client's exit; Unknown until the node classified it</summary>
		public UnrealProcessResult ExitResult { get; set; } = UnrealProcessResult.Unknown;

		/// <summary>The reason the classification gave</summary>
		public string ExitReason { get; set; } = "";

		/// <summary>The exit code the classification gave</summary>
		public int ExitCode { get; set; }

		/// <summary>True when the test killed the client instead of letting it exit on its own</summary>
		public bool bWasKilled { get; set; }

		/// <summary>The client process's own exit code where the device reports one, else null</summary>
		public int? ProcessExitCode { get; set; }
	}

	/// <summary>
	/// The client's boot verdict, the same on every platform: the boot-test checks of UE.PackagedSmokeTest. The client loaded the
	/// expected map, and it exited on its own with a clean exit verdict (PackagedSmokeTestRules.EvaluateClientExit).
	/// </summary>
	public static class LaunchOnClientBoot
	{
		/// <summary>Logged by the engine after every map load; copied from UE.PackagedSmokeTest (FirstMapLoadPattern), whose pattern is private</summary>
		private static readonly Regex AnyMapLoadPattern = new Regex(@"Took \S+ seconds to LoadMap\(([^)]*)\)");

		/// <summary>
		/// Passed when the client loaded its map and exited cleanly; otherwise failed with one line per broken check. Reads only the run
		/// it is given, so the test can call it on its tick.
		/// </summary>
		public static LaunchOnCheckResult Judge(LaunchOnClientRun Run)
		{
			if (Run == null)
			{
				throw new ArgumentNullException(nameof(Run));
			}

			List<string> Reasons = new List<string>();
			string ExpectedMap = Run.ExpectedMap ?? "";
			if (!HasLoadedMap(Run.ClientLog, ExpectedMap))
			{
				Reasons.Add(ExpectedMap.Length > 0
					? $"The client did not load {ExpectedMap}: no 'Took ... seconds to LoadMap(...{ExpectedMap})' line in its log"
					: "The client loaded no map: no 'Took ... seconds to LoadMap(...)' line in its log");
			}

			PackagedSmokeTestRules.ClientExitVerdict Exit = PackagedSmokeTestRules.EvaluateClientExit(Run.ExitResult, Run.ExitCode, Run.bWasKilled, Run.ProcessExitCode);
			if (!Exit.bClean)
			{
				Reasons.Add($"Client exit was not clean: {Run.ExitResult}, process exit code {Exit.ProcessExitCodeText}, WasKilled={Run.bWasKilled} ({Run.ExitReason})");
			}

			return Reasons.Count == 0 ? LaunchOnCheckResult.Pass() : LaunchOnCheckResult.Fail(string.Join("\n", Reasons));
		}

		/// <summary>
		/// True when the log has a map load of ExpectedMap, or of any map when ExpectedMap is empty. The expected map is matched whole
		/// against the long package name, as UE.PackagedSmokeTest matches it.
		/// </summary>
		private static bool HasLoadedMap(string ClientLog, string ExpectedMap)
		{
			Regex Pattern = ExpectedMap.Length > 0
				? new Regex(@"LoadMap\((?:[^)]*/)?" + Regex.Escape(ExpectedMap) + @"\)")
				: AnyMapLoadPattern;
			return Pattern.IsMatch(ClientLog ?? "");
		}
	}

	/// <summary>
	/// The package removal after the run, through the client platform's package verifier (<see cref="IPackageVerifier.RemovalCheck"/>),
	/// chosen and run with the rules UE.PackagedSmokeTest uses
	/// </summary>
	public static class LaunchOnPackageRemoval
	{
		/// <summary>Name of the check in its messages</summary>
		public const string CheckName = "Package removal check";

		/// <summary>
		/// The package verifier for the client platform: -PackageVerifier= names it, else the one engine verifier that supports the
		/// platform (<see cref="PackageVerifiers.Select(IEnumerable{IPackageVerifier}, UnrealTargetPlatform, string)"/>), with the test's
		/// arguments applied. Raises <see cref="PackageVerifierException"/> when none can be chosen or its options are invalid.
		/// </summary>
		public static IPackageVerifier SelectVerifier(IEnumerable<IPackageVerifier> Candidates, UnrealTargetPlatform Platform, string Override, string[] Arguments)
		{
			IPackageVerifier Verifier = PackageVerifiers.Select(Candidates, Platform, Override);
			Verifier.ApplyArguments(Arguments ?? Array.Empty<string>());
			return Verifier;
		}

		/// <summary>
		/// Arguments with -PackageHost= set to Host unless they already name one. Launch On packages on the editor's machine, which is
		/// the machine running this test, so the packaging host is known without the test list passing it.
		/// </summary>
		public static string[] WithPackageHost(string[] Arguments, UnrealTargetPlatform Host)
		{
			string[] Given = Arguments ?? Array.Empty<string>();
			bool bNamed = Given.Any(Argument => Argument.TrimStart('-').StartsWith("PackageHost=", StringComparison.OrdinalIgnoreCase));
			return bNamed ? Given : Given.Append($"-PackageHost={Host}").ToArray();
		}

		/// <summary>
		/// The removal check of Verifier as a package check for PackagedSmokeTestRules.RunPackageCheck, which turns a check that can't
		/// run, or one that returns no findings, into an interrupt
		/// </summary>
		internal static PackagedSmokeTestRules.PackageCheck CreateCheck(IPackageVerifier Verifier, Func<IAppInstall> GetInstall, Action<PackageCheckResult> Report)
		{
			return new PackagedSmokeTestRules.PackageCheck(CheckName,
				() => PackageVerifiers.RequireFindings(Verifier.RemovalCheck.RemoveAndVerify(GetInstall()), CheckName, Verifier.Name),
				Report);
		}

		/// <summary>Failed, with every failure message on its own line, when the removal check found a failure; else passed</summary>
		public static LaunchOnCheckResult ToCheckResult(PackageCheckResult Result)
		{
			if (Result == null)
			{
				throw new ArgumentNullException(nameof(Result));
			}
			return Result.Passed
				? LaunchOnCheckResult.Pass()
				: LaunchOnCheckResult.Fail(string.Join("\n", Result.Failures.Select(Failure => Failure.ToString())));
		}
	}

	/// <summary>
	/// Turns the client checks into the verdict the node writes to the done file
	/// </summary>
	public static class LaunchOnClientVerdicts
	{
		/// <summary>
		/// Pass only when the boot check passed and the wrong-build guard found nothing; otherwise Fail, with every reason on its own
		/// line. A missing boot result is a Fail.
		/// </summary>
		public static LaunchOnClientVerdict Decide(LaunchOnCheckResult Boot, IReadOnlyList<string> GuardReasons, out string Reason)
		{
			List<string> Reasons = new List<string>();
			if (Boot == null)
			{
				Reasons.Add("The client was not judged");
			}
			else if (!Boot.bPassed)
			{
				Reasons.Add(Boot.Reason);
			}
			Reasons.AddRange((GuardReasons ?? Array.Empty<string>()).Where(GuardReason => !string.IsNullOrWhiteSpace(GuardReason)));

			Reason = string.Join("\n", Reasons);
			return Reasons.Count == 0 ? LaunchOnClientVerdict.Pass : LaunchOnClientVerdict.Fail;
		}
	}
}
