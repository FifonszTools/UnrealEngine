// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using AutomationTool;
using Gauntlet;
using System;
using System.Collections.Generic;
using System.Linq;
using System.Text.RegularExpressions;
using Gauntlet.TestTracking;
using UnrealBuildTool;

namespace UE
{
	/// <summary>
	/// Configuration parameters for the packaged smoke test
	/// </summary>
	public class PackagedSmokeTestConfiguration : UnrealTestConfiguration
	{
		/// Package verifier that checks the package output, by name. Optional: when not set, the engine verifier that supports the client
		/// platform is used (selection rules: PackageVerifiers in Gauntlet.PackageVerifier.cs). Verifiers live in the platforms' Gauntlet
		/// folders and read their own options from the test's arguments; see the verifier's own documentation.
		[AutoParam]
		public string PackageVerifier = "";

		/// How many seconds the client must stay running (after the expected map loads, or after launch for Shipping).
		/// 30 s outlasts post-load streaming and the first GC; raise it for heavy projects.
		[AutoParam]
		public int AliveSeconds = 30;

		/// Extra -seconds= time a non-Shipping client gets before the alive window; it is launched with -seconds=BootBudgetSeconds+AliveSeconds so it exits on its own.
		/// The engine timer starts counting after init and the startup map load, so this does not bound boot.
		[AutoParam]
		public int BootBudgetSeconds = 60;

		/// Map the client must load before the alive window starts, e.g. Lvl_FirstPerson. Optional: when not set, the client's launch map
		/// (-Map or the role's MapOverride) is used, else the project's GameDefaultMap (client platform's Engine config), and when that
		/// can't be read the first map load is accepted with a warning. Not used for Shipping (no log).
		[AutoParam]
		public string ExpectedMap = "";

		/// Seconds on top of the -seconds= timer a non-Shipping client gets to exit on its own before the test fails; the expected map
		/// must also load within BootBudgetSeconds plus this margin of launch. -seconds= does not count init, the first frames or
		/// shutdown, so slow first launches (obb mount, shader cache) may need more.
		[AutoParam]
		public int ExitGraceSeconds = 60;
	}

	/// <summary>
	/// Smoke test for a packaged project, run after the build is installed. A boot test (<see cref="BootTest{TConfigClass}"/>: parameter
	/// check before start, log idle timeout, client log present, GameVer from GetVerificationCommands) whose client does not quit once
	/// booted: it waits for the expected map (-ExpectedMap, else the launch map, else the project's GameDefaultMap), keeps the client alive
	/// for AliveSeconds and checks it then exits on its own (engine -seconds= timer) with a clean exit verdict (the base class log
	/// classification, plus process exit code 0 where the device reports a real one, IProcessExitCodeSource).
	/// After the run, the client platform's package verifier (IPackageVerifier, one per platform in its Gauntlet folder) checks the package
	/// output, and after the last pass its removal check (IPackageRemovalCheck) removes the installed package, where there is one.
	/// GameVer is checked after the run, before the package check. Shipping and Test clients write no engine log by default, so for
	/// them it only checks the client stays alive for AliveSeconds before it is stopped.
	/// </summary>
	public class PackagedSmokeTest : BootTest<PackagedSmokeTestConfiguration>
	{
		/// Steps of the run, each a framework phase, so a failure is attributed to its step in the report: waiting for the expected map,
		/// the alive window, waiting for the client's own timed exit, then the package checks after the run
		private const string BootStep = "Boot";
		private const string AliveStep = "Alive";
		private const string AwaitingExitStep = "Awaiting exit";
		private const string PackageCheckStep = "Package check";

		/// Recent raw client lines kept for the failure printout; must be >= RecentLinesToPrint
		private const int RecentLineCapacity = 200;

		/// Enough to show the last frames before an exit without flooding the Horde step log
		private const int RecentLinesToPrint = 80;

		/// Where the project's default map is set, in the client platform's Engine config hierarchy
		private const string GameMapsSettingsSection = "/Script/EngineSettings.GameMapsSettings";
		private const string GameDefaultMapKey = "GameDefaultMap";

		/// GameVer logs the branch and configuration
		private const string GameVerCommand = "GameVer";

		/// Logged by the engine after every map load. Used when no expected map is known.
		private static readonly Regex FirstMapLoadPattern = new Regex(@"Took \S+ seconds to LoadMap\(([^)]*)\)");

		/// Logged by the platform's F...Misc::RequestExit when the engine's -seconds= timer ends the run. If the engine logs another
		/// reason for the timer exit, this pattern must match it too.
		private static readonly Regex TimedExitPattern = new Regex(@"F\w*Misc::RequestExit\(0, FEngineLoop::Tick\.Benchmarking\)");

		/// Logged when the engine accepts the exit request
		private static readonly Regex EngineExitPattern = new Regex(@"Engine exit requested \(reason: ");

		/// Raw lines printed in the failure diagnosis on top of the last RecentLinesToPrint lines:
		/// GameVer output, map loads, exit requests, the command line, and fatal errors or error lines
		private static readonly Regex DiagnosisPattern = new Regex(@"GameVer|Branch: |Configuration: |LoadMap|RequestExit|Engine exit requested|LogAutomationCommandLine|Fatal|Error:");

		/// Matching lines kept for the failure printout (the last ones win): enough for GameVer, the map loads and the exit lines plus a burst of errors
		private const int DiagnosisLineCapacity = 200;

		/// The client process's own exit code where the device reports one; the default reads it from local processes only
		private readonly IProcessExitCodeSource ExitCodeSource = new LocalProcessExitCodeSource();

		private IPackageVerifier Verifier;
		private ILogStreamReader LogReader;
		private Regex ExpectedMapPattern;
		private string ExpectedMapName;
		private string LoadedMapName;
		private bool bNoLog;

		private DateTime LaunchTime;

		private bool bSawExpectedMap;
		private double MapSeenSeconds;
		private bool bSawTimedExit;
		private bool bSawEngineExit;
		private bool bSelfExitChecksPassed;
		private bool bClientExitVerified;

		private readonly Queue<string> RecentLines = new Queue<string>();
		private readonly Queue<string> DiagnosisLines = new Queue<string>();
		private bool bDiagnosisPrinted;

		private bool bAliveWindowMet;
		private bool bStepFailed;
		private bool bStepInterrupted;
		private bool bResultDecided;

		/// <summary>
		/// Default constructor
		/// </summary>
		/// <param name="InContext">Test context: build, options and the role contexts</param>
		public PackagedSmokeTest(Gauntlet.UnrealTestContext InContext)
			: base(InContext)
		{
		}

		// The base Type is the same "UE.PackagedSmokeTest(Suite)" key, built from the class name
		protected override string HordeReportTestKey => Type;
		protected override string HordeReportTestName => nameof(PackagedSmokeTest);

		private bool IsNoLogClient()
		{
			return PackagedSmokeTestRules.HasNoEngineLog(Context.GetRoleContext(UnrealTargetRole.Client).Configuration);
		}

		/// <summary>
		/// Returns the configuration description for this test
		/// </summary>
		/// <returns></returns>
		public override PackagedSmokeTestConfiguration GetConfiguration()
		{
			// BootTest requires the client role and adds GameVer (GetVerificationCommands) to its ExecCmds
			PackagedSmokeTestConfiguration Config = base.GetConfiguration();

			// Shipping and Test write no log (HasNoEngineLog), so the timed exit only applies to the other configurations
			if (!IsNoLogClient())
			{
				// The engine ends the run itself after this many seconds of ticking. It reads SECONDS= as a substring match, so no other
				// argument on this command line may end in "seconds=".
				Config.RequireRole(UnrealTargetRole.Client).CommandLineParams.Add("seconds", GetTimedExitSeconds(Config));

				// After the alive window the client idles, logging nothing, until the -seconds= timer ends it, so the log-silence
				// check must not call that tail a hang. Real hangs still fail on the boot and exit deadlines. A threshold of 0 (off)
				// is left alone.
				if (Config.LogSilenceWarningThreshold > 0)
				{
					Config.LogSilenceWarningThreshold = Math.Max(Config.LogSilenceWarningThreshold, GetTimedExitSeconds(Config) + Config.ExitGraceSeconds);
				}
			}

			return Config;
		}

		/// <summary>
		/// The client must stay running for the alive window and end through its own -seconds= timer, so it does not quit once booted
		/// </summary>
		protected override bool ShouldQuitAfterBoot()
		{
			return false;
		}

		/// <summary>
		/// A client without an engine log (Shipping, Test) never logs engine init, so the base check would call every run stuck and dump the
		/// client before the planned stop after AliveSeconds, logging the dump as errors. Without a log a startup hang can't be told from a
		/// normal run, so no dump is taken for it here; MaxDuration and TimedOut stops still dump.
		/// </summary>
		protected override bool HasRunningRoleStuckInStartup()
		{
			return !IsNoLogClient() && base.HasRunningRoleStuckInStartup();
		}

		/// <summary>
		/// GameVer for the configuration check. It also copies the version string to the clipboard on desktop; the base class clears the
		/// clipboard on build machines before and after each test. None without an engine log (Shipping, Test). The output is checked in
		/// OnRoleResultsSettled, before the package check, not in VerifyBootLog: BootTest calls that only on a passing result, so a
		/// package check that could not run (an interrupt) would hide a wrong configuration.
		/// </summary>
		protected override IEnumerable<string> GetVerificationCommands()
		{
			if (!IsNoLogClient())
			{
				yield return GameVerCommand;
			}
		}

		/// <summary>
		/// Checks the parameters and chooses the package verifier. A problem here is a setup problem, not the behaviour under test, so it is
		/// reported as an interrupt; BootTest then fails the test at start (the executor records that as Interrupted too).
		/// </summary>
		protected override bool ValidateParams()
		{
			PackagedSmokeTestConfiguration Config = GetCachedConfiguration();
			UnrealTargetPlatform ClientPlatform = Context.GetRoleContext(UnrealTargetRole.Client).Platform;
			bool bValid = true;

			// The package check is the platform's: -PackageVerifier= names the verifier, else the client platform picks it
			Verifier = null;
			try
			{
				IPackageVerifier Selected = PackageVerifiers.Select(PackageVerifiers.FindAll(), ClientPlatform, Config.PackageVerifier);
				Selected.ApplyArguments(Context.TestParams.AllArguments);
				Verifier = Selected;
				Log.Info("Package verifier: {Name} for {Platform}", Verifier.Name, ClientPlatform);
			}
			catch (PackageVerifierException Ex)
			{
				Reporter.Instance.Interrupt("UE.PackagedSmokeTest can't check this package: {Message}", Ex.Message);
				bValid = false;
			}

			// A cook-on-the-fly client reads its content from the cook server, so there is no packaged content to check
			// (staging skips the UFS files, CopyBuildToStagingDirectory.Automation.cs CopyUsingStagingManifest)
			if (Context.BuildInfo.IsCookOnTheFly)
			{
				Reporter.Instance.Interrupt("UE.PackagedSmokeTest needs a packaged build; cook on the fly is not supported");
				bValid = false;
			}

			if (Config.AliveSeconds <= 0)
			{
				Reporter.Instance.Interrupt("UE.PackagedSmokeTest requires -AliveSeconds greater than 0 (got {Seconds})", Config.AliveSeconds);
				bValid = false;
			}

			if (Config.BootBudgetSeconds <= 0)
			{
				Reporter.Instance.Interrupt("UE.PackagedSmokeTest requires -BootBudgetSeconds greater than 0 (got {Seconds})", Config.BootBudgetSeconds);
				bValid = false;
			}

			if (Config.ExitGraceSeconds <= 0)
			{
				Reporter.Instance.Interrupt("UE.PackagedSmokeTest requires -ExitGraceSeconds greater than 0 (got {Seconds})", Config.ExitGraceSeconds);
				bValid = false;
			}

			// The executor stops the test at MaxDuration (default 600, UnrealTestConfiguration.cs), so it must outlast the test's own deadline
			int RequiredSeconds = PackagedSmokeTestRules.GetRequiredMaxDurationSeconds(IsNoLogClient(), Config.AliveSeconds, Config.BootBudgetSeconds, Config.ExitGraceSeconds);
			if (Config.MaxDuration > 0 && Config.MaxDuration <= RequiredSeconds)
			{
				Reporter.Instance.Interrupt("UE.PackagedSmokeTest requires -MaxDuration above {Required}s for these settings (got {MaxDuration})", RequiredSeconds, Config.MaxDuration);
				bValid = false;
			}

			// BootTest ends a run whose log shows no editor-busy activity for -LogIdleTimeout (600 s unless set, UE.BootTest.cs GetConfiguration),
			// and a game client may log none of it, so that timeout must outlast the test's own deadline too
			float LogIdleSeconds = Globals.Params.ParseValue("LogIdleTimeout", 0.0f);
			LogIdleSeconds = LogIdleSeconds > 0 ? LogIdleSeconds : 600;
			if (LogIdleSeconds <= RequiredSeconds)
			{
				Reporter.Instance.Interrupt("UE.PackagedSmokeTest requires -LogIdleTimeout above {Required}s for these settings (got {Seconds})", RequiredSeconds, LogIdleSeconds);
				bValid = false;
			}

			return bValid;
		}

		/// <summary>
		/// Called to begin the test.
		/// </summary>
		/// <param name="Pass"></param>
		/// <param name="InNumPasses"></param>
		/// <returns></returns>
		public override bool StartTest(int Pass, int InNumPasses)
		{
			bNoLog = IsNoLogClient();

			// BootTest returns false when ValidateParams failed, before anything is launched
			if (!base.StartTest(Pass, InNumPasses))
			{
				return false;
			}

			PackagedSmokeTestConfiguration Config = GetCachedConfiguration();

			LaunchTime = DateTime.Now;
			LogReader = null;
			bSawExpectedMap = false;
			MapSeenSeconds = 0;
			bSawTimedExit = false;
			bSawEngineExit = false;
			bSelfExitChecksPassed = false;
			bClientExitVerified = false;
			RecentLines.Clear();
			DiagnosisLines.Clear();
			bDiagnosisPrinted = false;
			bAliveWindowMet = false;
			bStepFailed = false;
			bStepInterrupted = false;
			bResultDecided = false;
			LoadedMapName = null;

			BeginSteps();

			ExpectedMapName = null;
			ExpectedMapPattern = null;
			if (!bNoLog)
			{
				ExpectedMapName = ResolveExpectedMap(Config);
				// Matches the long package name in the engine's "Took ... seconds to LoadMap(...)" line
				ExpectedMapPattern = ExpectedMapName != null
					? new Regex(@"LoadMap\((?:[^)]*/)?" + Regex.Escape(ExpectedMapName) + @"\)")
					: FirstMapLoadPattern;

				CheckTimedExitArgument();
			}
			else if (!string.IsNullOrEmpty(Config.ExpectedMap))
			{
				Reporter.Instance.Warning("-ExpectedMap={Map} is ignored: a {Configuration} client has no log to show the map load", Config.ExpectedMap, Context.GetRoleContext(UnrealTargetRole.Client).Configuration);
			}

			return true;
		}

		/// <summary>
		/// Called periodically while the test is running to allow code to monitor health.
		/// </summary>
		public override void TickTest()
		{
			// BootTest's tick: the base class marks the test complete when the client has exited, and BootTest ends it as TimedOut
			// when the log stays idle for -LogIdleTimeout
			base.TickTest();

			if (bResultDecided)
			{
				return;
			}

			if (!bNoLog)
			{
				ReadClientLog();
			}

			if (GetTestStatus() == TestStatus.Complete)
			{
				if (GetTestResult() == TestResult.TimedOut)
				{
					// Ended by BootTest's log idle timeout or the platform's app watch, which reported why
					bResultDecided = true;
					PrintDiagnosis();
					return;
				}

				OnClientExited();
				return;
			}

			PackagedSmokeTestConfiguration Config = GetCachedConfiguration();

			AdvanceStep(Config);

			if (bResultDecided || bNoLog)
			{
				return;
			}

			// The client must end itself through the -seconds= timer; the test never kills it to pass
			int ExitDeadlineSeconds = GetTimedExitSeconds(Config) + Config.ExitGraceSeconds;
			double SecondsSinceLaunch = (DateTime.Now - LaunchTime).TotalSeconds;
			if (SecondsSinceLaunch > ExitDeadlineSeconds)
			{
				if (PackagedSmokeTestRules.IsSlowBoot(MapSeenSeconds, GetTimedExitSeconds(Config), ExitDeadlineSeconds))
				{
					FailTest("Client booted too slowly to exit by {Deadline}s: it loaded the map {MapSeen:0}s after launch, and its -seconds={Seconds} timer counts from about then",
						ExitDeadlineSeconds, MapSeenSeconds, GetTimedExitSeconds(Config));
				}
				else if (CurrentStep == AwaitingExitStep)
				{
					FailTest("Client did not exit on its own within {Deadline}s (-seconds={Seconds})", ExitDeadlineSeconds, GetTimedExitSeconds(Config));
				}
				else
				{
					FailTest("Client did not exit on its own within {Deadline}s (-seconds={Seconds}); still in phase {Phase}", ExitDeadlineSeconds, GetTimedExitSeconds(Config), CurrentStep);
				}
			}
		}

		/// <summary>
		/// Moves from the boot step to the alive step when the expected map loads, and ends the alive window after AliveSeconds
		/// </summary>
		private void AdvanceStep(PackagedSmokeTestConfiguration Config)
		{
			switch (CurrentStep)
			{
				case BootStep:
					if (bSawExpectedMap)
					{
						Log.Info("Client loaded {Map} {Seconds:0}s after launch. Checking it stays running for {Alive}s", ExpectedMapName ?? LoadedMapName, MapSeenSeconds, Config.AliveSeconds);
						StartStep(AliveStep);
					}
					else
					{
						// A map seen later can't fit the alive window before the exit deadline (timer + grace), so the run would fail anyway;
						// failing here names the slow boot instead of a missed exit
						int BootDeadlineSeconds = PackagedSmokeTestRules.GetBootDeadlineSeconds(Config.BootBudgetSeconds, Config.ExitGraceSeconds);
						double SecondsSinceLaunch = (DateTime.Now - LaunchTime).TotalSeconds;
						if (SecondsSinceLaunch > BootDeadlineSeconds)
						{
							FailTest("Client did not load {Map} within {Deadline}s of launch (BootBudgetSeconds {Boot} + ExitGraceSeconds {Grace})",
								ExpectedMapName ?? "a map", BootDeadlineSeconds, Config.BootBudgetSeconds, Config.ExitGraceSeconds);
						}
					}
					break;

				case AliveStep:
					if (GetSecondsInStep() >= Config.AliveSeconds)
					{
						bAliveWindowMet = true;
						Log.Info("Client stayed running for {Seconds}s", Config.AliveSeconds);

						if (bNoLog)
						{
							// No log to show a timed exit; the test stops the client and GetExitCodeAndReason accounts for it
							CompleteTest();
						}
						else
						{
							Log.Info("Waiting for the client to exit on its own (-seconds={Seconds})", GetTimedExitSeconds(Config));
							StartStep(AwaitingExitStep);
						}
					}
					break;
			}
		}

		private static int GetTimedExitSeconds(PackagedSmokeTestConfiguration Config)
		{
			return PackagedSmokeTestRules.GetTimedExitSeconds(Config.BootBudgetSeconds, Config.AliveSeconds);
		}

		/// <summary>
		/// The client's command line as launched (job arguments included) must carry exactly one -seconds= and no other argument
		/// ending in "seconds=", or the engine may read a different timer value than the one this test waits for. A clash comes from
		/// the job's arguments, a setup problem, so the test ends at once as an interrupt (it can't be checked in ValidateParams: the
		/// command line exists only after launch).
		/// </summary>
		private void CheckTimedExitArgument()
		{
			string CommandLine = TestInstance?.ClientApps?.FirstOrDefault()?.CommandLine;
			if (CommandLine == null)
			{
				Log.Info("-seconds= check: the client's command line is not available, so it is not checked");
				return;
			}

			(int TimerArgCount, bool bOtherSecondsArg) = PackagedSmokeTestRules.CountTimerArguments(CommandLine);
			if (TimerArgCount != 1 || bOtherSecondsArg)
			{
				InterruptStep("-seconds= check: the client command line has {Count} -seconds= arguments{Other}; it must have exactly the one this test adds",
					TimerArgCount, bOtherSecondsArg ? " and another argument ending in 'seconds='" : "");
				// Nothing timed after this can be trusted, so the run ends here as an interrupt instead of failing later on the wrong timer
				CompleteTest();
			}
		}

		/// <summary>
		/// Called when the test is stopped. Makes sure every stop has a result before the base class saves artifacts
		/// </summary>
		/// <param name="InReason"></param>
		public override void StopTest(StopReason InReason)
		{
			if (!bResultDecided)
			{
				DecideResult(InReason == StopReason.MaxDuration ? TestResult.TimedOut : TestResult.Failed);
				Reporter.Instance.Failure("Test stopped ({Reason}) in phase {Phase} before it finished", InReason, CurrentStep ?? "none");
				PrintDiagnosis();
			}

			base.StopTest(InReason);
		}

		/// <summary>
		/// A client without an engine log (Shipping, Test) gives the base class nothing to read, so it reads its stop as an engine init failure.
		/// That is turned into a clean exit only when this test stopped a client that stayed running for the whole alive window.
		/// Other configurations pass only if the client exited on its own and the base class reads that exit as clean (fatal errors and ensures are checked first).
		/// </summary>
		protected override UnrealProcessResult GetExitCodeAndReason(StopReason InReason, UnrealLog InLog, UnrealRoleArtifacts InArtifacts, out string ExitReason, out int ExitCode)
		{
			UnrealProcessResult Result = base.GetExitCodeAndReason(InReason, InLog, InArtifacts, out ExitReason, out ExitCode);

			if (!bNoLog && bSelfExitChecksPassed && InArtifacts.SessionRole.RoleType.IsClient())
			{
				bClientExitVerified = true;

				// The base class reports 0 for any requested exit, so the process's own exit code is checked too where the device reports
				// a real one. Where it doesn't, the exit code is reported as not checked, never as 0.
				PackagedSmokeTestRules.ClientExitVerdict Verdict = PackagedSmokeTestRules.EvaluateClientExit(Result, ExitCode, InArtifacts.AppInstance.WasKilled, ExitCodeSource.GetProcessExitCode(InArtifacts.AppInstance));
				if (!Verdict.bClean)
				{
					bSelfExitChecksPassed = false;
					FailTest("Client exit was not clean: {Result}, process exit code {Code}, WasKilled={Killed} ({Reason})", Result, Verdict.ProcessExitCodeText, InArtifacts.AppInstance.WasKilled, ExitReason);
				}
				else
				{
					Log.Info("Client exit verdict: {Result}, process exit code {Code} ({Reason})", Result, Verdict.ProcessExitCodeText, ExitReason);
				}
			}

			if (Result == UnrealProcessResult.InitializationFailure
				&& bNoLog
				&& bAliveWindowMet
				&& InReason == StopReason.Completed
				&& InArtifacts.SessionRole.RoleType.IsClient()
				&& InArtifacts.AppInstance.WasKilled)
			{
				ExitReason = $"{Context.GetRoleContext(UnrealTargetRole.Client).Configuration} client has no engine log; it stayed running for {GetCachedConfiguration().AliveSeconds}s and was stopped by the test";
				ExitCode = 0;
				return UnrealProcessResult.ExitOk;
			}

			return Result;
		}

		/// <summary>
		/// After the run, with the client's artifacts saved and before the report, so what these checks report decides the result
		/// (order and rules: PackagedSmokeTestRules.RunAfterRunChecks). The package output on the host does not change during the run, so
		/// it is checked here, outside the client's timed run. The session installs once and reuses the install on later passes unless
		/// ReinstallPerPass is set (Gauntlet.UnrealSession.cs RoleNeedsInstall), so the removal check runs after the last pass only.
		/// The run step stays open until here, so the exit verdict and GameVer are reported in it; the package checks get their own step.
		/// </summary>
		protected override void OnRoleResultsSettled()
		{
			base.OnRoleResultsSettled();

			List<PackagedSmokeTestRules.PackageCheck> PackageChecks = new List<PackagedSmokeTestRules.PackageCheck>();
			if (Verifier != null)
			{
				IPackageVerifier Checked = Verifier;
				PackageChecks.Add(new PackagedSmokeTestRules.PackageCheck("Package output check",
					() => PackageVerifiers.RequireFindings(Checked.VerifyPackageOutput(GetClientAppConfig()), "Package output check", Checked.Name),
					Result => ReportPackageCheck(Result, false)));

				if (PackagedSmokeTestRules.ShouldRemovePackage(GetCurrentPass(), GetNumPasses(), UnrealApp != null && UnrealApp.ReinstallPerPass))
				{
					// The removal check's messages carry device output, so they are masked like the client log
					PackageChecks.Add(new PackagedSmokeTestRules.PackageCheck("Package removal check",
						() => PackageVerifiers.RequireFindings(Checked.RemovalCheck.RemoveAndVerify(GetClientInstall()), "Package removal check", Checked.Name),
						Result => ReportPackageCheck(Result, true)));
				}
			}

			PackagedSmokeTestRules.RunAfterRunChecks(bNoLog, bClientExitVerified, GetTestResult,
				Message => Reporter.Instance.Interrupt("{Message}", Message), CheckGameVersion, PackageChecks, () => StartStep(PackageCheckStep));
			EndOpenStep();
		}

		/// <summary>
		/// GameVer must report the client's configuration
		/// </summary>
		private void CheckGameVersion()
		{
			UnrealLogParser Parser = RoleResults?.FirstOrDefault(RoleResult => RoleResult.Artifacts.SessionRole.RoleType.IsClient())?.LogSummary?.GetParser();
			string Reported = Parser?.GetAllMatches(PackagedSmokeTestRules.GameVersionPattern).Select(GameVersion => PackagedSmokeTestRules.GetReportedConfiguration(GameVersion.Value)).FirstOrDefault();
			string Problem = PackagedSmokeTestRules.DescribeConfigurationProblem(Reported, Context.GetRoleContext(UnrealTargetRole.Client).Configuration.ToString());
			if (Problem != null)
			{
				Reporter.Instance.Failure("GameVer: {Problem}", Problem);
				PrintDiagnosis();
			}
			else
			{
				Log.Info("GameVer: client reported Configuration: {Reported}", Reported);
			}
		}

		/// <summary>
		/// The client role's install, or null when the session has none
		/// </summary>
		private IAppInstall GetClientInstall()
		{
			return UnrealApp?.RolesToInstalls.Where(Pair => Pair.Key.RoleType.IsClient()).Select(Pair => Pair.Value).FirstOrDefault();
		}

		/// <summary>
		/// The client role's app config (build and project), or null before the session has one
		/// </summary>
		private UnrealAppConfig GetClientAppConfig()
		{
			return UnrealApp?.RolesToConfigs.Where(Pair => Pair.Key.RoleType.IsClient()).Select(Pair => Pair.Value).FirstOrDefault();
		}

		/// <summary>
		/// Reports a package check in the order it was found: failures and warnings through the Reporter, details as log lines. A failure
		/// fails the test, also one already ended as an interrupt (a package problem outranks a harness one). With bMaskArguments, text
		/// arguments are masked like the client log (device output).
		/// </summary>
		private void ReportPackageCheck(PackageCheckResult Result, bool bMaskArguments)
		{
			foreach (PackageCheckMessage Message in Result.Messages)
			{
				object[] Args = bMaskArguments ? Message.Args.Select(Arg => Arg is string Text ? PackagedSmokeTestRules.Redact(Text) : Arg).ToArray() : Message.Args;
				switch (Message.Severity)
				{
					case PackageCheckSeverity.Failure:
						Reporter.Instance.Failure(Message.Format, Args);
						break;
					case PackageCheckSeverity.Warning:
						Reporter.Instance.Warning(Message.Format, Args);
						break;
					default:
						Log.Info(Message.Format, Args);
						break;
				}
			}

			SetUnrealTestResult(PackagedSmokeTestRules.GetResultAfterPackageCheck(Result, GetTestResult()));
			if (!Result.Passed)
			{
				PrintDiagnosis();
			}
		}

		/// <summary>
		/// Returns the short name of the map the client must load: -ExpectedMap if given, else the map Gauntlet launches the client on
		/// (the client role's MapOverride, else -Map), else the project's GameDefaultMap from its Engine config for the client platform.
		/// Returns null when none is available; the first map load is then accepted.
		/// </summary>
		private string ResolveExpectedMap(PackagedSmokeTestConfiguration Config)
		{
			UnrealTestRole Client = Config.RequireRole(UnrealTargetRole.Client);
			(string ChosenMap, string Source) = PackagedSmokeTestRules.ChooseExpectedMap(Config.ExpectedMap, Client.MapOverride, Config.Map);
			if (ChosenMap != null)
			{
				Log.Info("ExpectedMap: {Map} (from {Source})", ChosenMap, Source);
				return ChosenMap;
			}

			// Same config read Gauntlet does for the Android File Server settings (Gauntlet.TargetDeviceAndroid.cs UsingAndroidFileServer).
			// A missing project or config is not a test failure: the first map load is accepted instead, with a warning.
			EpicGames.Core.FileReference ProjectFile = GetClientAppConfig()?.ProjectFile ?? Context.BuildInfo.ProjectPath;
			UnrealTargetPlatform ClientPlatform = Context.GetRoleContext(UnrealTargetRole.Client).Platform;
			string DefaultMap = null;
			if (ProjectFile == null || !EpicGames.Core.FileReference.Exists(ProjectFile))
			{
				Log.Info("ExpectedMap: project file {File} not found on this agent, so its config can't be read", ProjectFile != null ? ProjectFile.GetFileName() : "<none>");
			}
			else
			{
				try
				{
					ConfigHierarchy EngineConfig = ConfigCache.ReadHierarchy(ConfigHierarchyType.Engine, ProjectFile.Directory, ClientPlatform);
					if (EngineConfig.GetString(GameMapsSettingsSection, GameDefaultMapKey, out string Value))
					{
						DefaultMap = PackagedSmokeTestRules.GetShortMapName(Value);
					}
				}
				catch (Exception Ex)
				{
					Log.Info("ExpectedMap: could not read the {Platform} Engine config of {Project}: {Message}", ClientPlatform, ProjectFile.GetFileNameWithoutExtension(), Ex.Message);
				}
			}

			if (string.IsNullOrEmpty(DefaultMap))
			{
				// A report-visible warning, so a run that only proves "some map loaded" is told apart from a full run
				Reporter.Instance.Warning("ExpectedMap: not set and no GameDefaultMap could be read; accepting the first map load. Pass -ExpectedMap to check the map.");
				return null;
			}

			Log.Info("ExpectedMap: {Map} (from GameDefaultMap)", DefaultMap);
			return DefaultMap;
		}

		/// <summary>
		/// Adds the run's steps in order, so a step the run never reaches is reported as not run, and starts the first one. Shipping and
		/// Test have no log to show the map load, so they start in the alive window.
		/// </summary>
		private void BeginSteps()
		{
			if (!bNoLog)
			{
				Phases.Add(BootStep);
			}
			Phases.Add(AliveStep);
			if (!bNoLog)
			{
				Phases.Add(AwaitingExitStep);
			}
			Phases.Add(PackageCheckStep);

			StartStep(bNoLog ? AliveStep : BootStep);
		}

		/// <summary>
		/// The step the run is in: the last one started, or null before the first
		/// </summary>
		private string CurrentStep => Phases.Current?.Name;

		private double GetSecondsInStep()
		{
			DateTime? StartedAt = Phases.Current?.StartedAt;
			return StartedAt.HasValue ? (DateTime.UtcNow - StartedAt.Value).TotalSeconds : 0;
		}

		/// <summary>
		/// Ends the open step and starts the next one
		/// </summary>
		private void StartStep(string Step)
		{
			EndOpenStep();
			Phases.Start(Step);
		}

		/// <summary>
		/// Ends the current step if it is still open; its outcome comes from what was reported in it
		/// </summary>
		private void EndOpenStep()
		{
			Phase Open = Phases.Current;
			if (Open != null && Open.Outcome == HordeReport.AutomatedTestSessionData.TestPhaseOutcome.Unknown)
			{
				Open.End();
			}
		}

		private void ReadClientLog()
		{
			if (LogReader == null)
			{
				LogReader = TestInstance.RunningRoles.First().AppInstance.GetLogBufferReader();
				if (LogReader == null)
				{
					// No log buffer yet; the next tick asks again
					return;
				}
			}

			// Raw lines, not UnrealLogStreamParser: its channel regex is unanchored and rewrites uncategorized lines. Each call returns only the new lines.
			foreach (string Line in LogReader.EnumerateNextLines())
			{
				RecentLines.Enqueue(Line);
				while (RecentLines.Count > RecentLineCapacity)
				{
					RecentLines.Dequeue();
				}

				if (DiagnosisPattern.IsMatch(Line))
				{
					DiagnosisLines.Enqueue(Line);
					while (DiagnosisLines.Count > DiagnosisLineCapacity)
					{
						DiagnosisLines.Dequeue();
					}
				}

				if (!bSawExpectedMap)
				{
					Match MapLoad = ExpectedMapPattern.Match(Line);
					if (MapLoad.Success)
					{
						bSawExpectedMap = true;
						// Host time, so it can trail the client's own load by up to a tick (500 ms) plus log latency
						MapSeenSeconds = (DateTime.Now - LaunchTime).TotalSeconds;
						// Only the first-map-load fallback captures the map name
						LoadedMapName = MapLoad.Groups.Count > 1 ? MapLoad.Groups[1].Value : null;
					}
				}

				if (!bSawTimedExit && TimedExitPattern.IsMatch(Line))
				{
					bSawTimedExit = true;
				}

				if (!bSawEngineExit && EngineExitPattern.IsMatch(Line))
				{
					bSawEngineExit = true;
				}
			}
		}

		/// <summary>
		/// Prints the client log lines that explain a failure, once per run. Log.Info only. IP addresses, device tags and the agent's
		/// machine and user name are masked; other text (paths, the command line) is printed as logged, and the full client log is
		/// saved as an artifact anyway.
		/// </summary>
		private void PrintDiagnosis()
		{
			if (bNoLog || bDiagnosisPrinted || LogReader == null)
			{
				return;
			}
			bDiagnosisPrinted = true;

			// Pick up anything logged since the last tick
			ReadClientLog();

			List<string> LastLines = RecentLines.Skip(Math.Max(0, RecentLines.Count - RecentLinesToPrint)).ToList();
			Log.Info("Last {Count} client log lines:", LastLines.Count);
			foreach (string Line in LastLines)
			{
				Log.Info("  {Line}", PackagedSmokeTestRules.Redact(Line));
			}

			Log.Info("Client log lines matching GameVer, LoadMap, exit or error markers (last {Count}, up to {Capacity}):", DiagnosisLines.Count, DiagnosisLineCapacity);
			foreach (string Line in DiagnosisLines)
			{
				Log.Info("  {Line}", PackagedSmokeTestRules.Redact(Line));
			}
		}

		private void OnClientExited()
		{
			double SecondsSinceLaunch = (DateTime.Now - LaunchTime).TotalSeconds;

			// The alive window may have ended in the same tick the client exited
			if (!bNoLog && CurrentStep == AliveStep)
			{
				AdvanceStep(GetCachedConfiguration());
			}

			if (CurrentStep == BootStep)
			{
				FailTest("Client exited after {Seconds:0}s before loading {Map}", SecondsSinceLaunch, ExpectedMapName ?? "a map");
			}
			else if (bNoLog)
			{
				FailTest("Client exited after {Seconds:0}s, before it stayed running for {Alive}s", SecondsSinceLaunch, GetCachedConfiguration().AliveSeconds);
			}
			else if (CurrentStep != AwaitingExitStep)
			{
				// The alive window is timed on the host from when it read the map load, which is never earlier than the client's own load
				FailTest("Client exited in phase {Phase} after {Seconds:0}s, before it stayed running for {Alive}s after loading the map (map seen {MapSeen:0}s after launch)",
					CurrentStep, SecondsSinceLaunch, GetCachedConfiguration().AliveSeconds, MapSeenSeconds);
			}
			else if ((!bSawTimedExit || !bSawEngineExit) && !ReadClientLogForExitLines())
			{
				FailTest("Client exited after {Seconds:0}s without the timed exit lines (RequestExit from FEngineLoop::Tick.Benchmarking: {Timed}, 'Engine exit requested': {Engine})", SecondsSinceLaunch, bSawTimedExit, bSawEngineExit);
			}
			else
			{
				// The exit code and kill state are checked when the role result is built (GetExitCodeAndReason)
				Log.Info("Client exited on its own after {Seconds:0}s through the -seconds= timer", SecondsSinceLaunch);
				bSelfExitChecksPassed = true;
				CompleteTest();
			}
		}

		/// <summary>
		/// The log reader can trail the exit check (on Android the exit is seen by polling the activity, the log comes through logcat), so
		/// the log is read once more before the exit lines are called missing. True when both lines are there after that read.
		/// </summary>
		private bool ReadClientLogForExitLines()
		{
			ReadClientLog();
			return bSawTimedExit && bSawEngineExit;
		}

		/// <summary>
		/// A step hit a setup or harness problem, not the behaviour under test; the test keeps going and ends as an interrupt unless a
		/// step also failed
		/// </summary>
		private void InterruptStep(string Message, params object[] Args)
		{
			bStepInterrupted = true;
			Reporter.Instance.Interrupt(Message, Args);
		}

		/// <summary>
		/// A step failed and the test ends now
		/// </summary>
		private void FailTest(string Message, params object[] Args)
		{
			bStepFailed = true;
			// Set the result before reporting so the reporter never has to work one out from role results that don't exist yet
			DecideResult(TestResult.Failed);
			Reporter.Instance.Failure(Message, Args);
			PrintDiagnosis();
		}

		private void CompleteTest()
		{
			DecideResult(PackagedSmokeTestRules.GetCompletedResult(bStepFailed, bStepInterrupted));
			if (bStepFailed)
			{
				PrintDiagnosis();
			}
		}

		private void DecideResult(TestResult Result)
		{
			if (GetTestStatus() != TestStatus.Complete)
			{
				MarkTestComplete();
			}

			bResultDecided = true;
			SetUnrealTestResult(Result);
		}
	}
}
