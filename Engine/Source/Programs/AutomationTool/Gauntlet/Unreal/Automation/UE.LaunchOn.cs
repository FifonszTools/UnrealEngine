// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Gauntlet;
using UnrealBuildTool;
using Log = Gauntlet.Log;

namespace UE
{
	/// <summary>
	/// Options of UE.LaunchOn
	/// </summary>
	public class LaunchOnConfig : AutomationTestConfig
	{
		/// <summary>
		/// Seconds the editor test waits for Launch On's cook, stage and deploy (its launcher task). Owned by the editor test; stated here
		/// so the node's deadlines can be checked against it. Keep in sync with LauncherTimeoutSeconds in LaunchOnTests.cpp.
		/// </summary>
		public const int EditorLauncherWaitSeconds = 2 * 60 * 60;

		/// <summary>
		/// Id of this run, put on the client's command line; the client echoes it in its log, which shows the client ran with this
		/// session's command line (not a launch left over from Launch On). Immutable, like SessionID.
		/// </summary>
		public string RunId { get; } = Guid.NewGuid().ToString("N");

		/// <summary>
		/// Seconds the editor test waits for the client verdict (the done file), passed on the editor's command line. Above the launcher
		/// wait plus the client launch and run, and under MaxDuration (3 h).
		/// </summary>
		[AutoParam(160 * 60)]
		public int ClientDoneDeadlineSeconds { get; set; }

		/// <summary>
		/// Seconds the node gives the deferred client launch (device calls and the platform's launch command, whose own default timeout
		/// is 15 min on Android) before it gives up on it
		/// </summary>
		[AutoParam(20 * 60)]
		public int ClientLaunchTimeoutSeconds { get; set; }

		/// <summary>
		/// Seconds the node gives the launched client to exit on its own (it quits through Automation SoftQuit once booted)
		/// </summary>
		[AutoParam(15 * 60)]
		public int ClientRunTimeoutSeconds { get; set; }

		/// <summary>
		/// Package verifier whose removal check removes the package after the run, by name. Optional: when not set, the engine verifier
		/// that supports the client platform is used (same rules as UE.PackagedSmokeTest, PackageVerifiers in Gauntlet.PackageVerifier.cs).
		/// </summary>
		[AutoParam("")]
		public string PackageVerifier { get; set; } = "";

		/// <summary>
		/// Map the client must load, e.g. Lvl_FirstPerson. Optional: when not set, the map in Launch On's staged command line is expected
		/// (the client launches with it), else the client's launch map (the role's MapOverride, else -Map), else any map load counts, with
		/// a warning. When set and Launch On staged another map, the test fails: the client can't load both.
		/// </summary>
		[AutoParam("")]
		public string ExpectedMap { get; set; } = "";

		/// <summary>
		/// The deferred client is launched by the node after the editor's Launch On deployed it, so it is not an automation worker:
		/// it gets only the base arguments, and the editor runs its test locally
		/// </summary>
		protected override bool IsPartOfThisSession(UnrealSessionRole Role)
		{
			return base.IsPartOfThisSession(Role) && !(Role.RoleType.IsClient() && Role.DeferredLaunch);
		}
	}

	/// <summary>
	/// Runs the editor's Launch On test (-RunTest), which cooks, stages and deploys the project to the device reserved for the client,
	/// then launches the deferred client on that device with the command line Launch On staged, judges it, and hands the verdict to the
	/// editor test through a done file. The editor stays up until then: it owns the Zen server the client reads from. E.g.
	/// RunUnreal -test=UE.LaunchOn -RunTest="Editor.LaunchOn" -platform=Android
	/// </summary>
	public class LaunchOn : AutomationNodeBase<LaunchOnConfig>
	{
		/// <summary>
		/// Logged by the editor test once Launch On reports a successful deploy; the client is launched after it. A prefix of DeployedLine
		/// in LaunchOnTests.cpp; keep in sync.
		/// </summary>
		public const string DeployedLine = "LaunchOn: deployed to";

		private enum EClientStage
		{
			WaitingForDeploy,
			Launching,
			Running,
			Judged,
		}

		/// <summary>What the tick hands the launch task, taken before it starts</summary>
		private sealed class ClientLaunchInputs
		{
			public UnrealSessionInstance Instance = null;
			public UnrealSessionRole Role = null;
			public IAppInstall Install = null;
			public UnrealAppConfig AppConfig = null;
			public GauntletCommandLine PreMergeCommandLine = null;
			public string SnapshotPath = "";
			public string ProjectDirectory = null;
			public DateTime NotBeforeUtc = DateTime.MinValue;
			public string ExpectedMapArgument = "";
			public string StartMap = "";
			public string StartMapSource = "";
		}

		/// <summary>What the launch task hands back to the tick; the task writes no field of the node</summary>
		private sealed class ClientLaunchResult
		{
			public string UpdateTimeAfter = "";
			public string UpdateTimeAfterLaunch = "";
			public string LaunchOnLine = "";
			public string ExpectedMap = "";
			public string ExpectedMapSource = "";
			public string StagedLineFailure = "";
			public IAppInstance Instance = null;
		}

		/// <summary>Seconds teardown waits for a launch task still in flight; the platform's launch call can't be cancelled</summary>
		private const int ClientLaunchSettleSeconds = 60;

		/// <summary>The client's process exit code where the device reports one (the same source UE.PackagedSmokeTest reads)</summary>
		private readonly IProcessExitCodeSource ExitCodeSource = new LocalProcessExitCodeSource();

		private IPackageVerifier PackageVerifier = null;
		private ILaunchOnPackageUpdateTime UpdateTimeReader = NoLaunchOnPackageUpdateTime.Instance;
		private ILaunchOnDeviceIdSource DeviceIdSource = NoLaunchOnDeviceId.Instance;
		private ILaunchOnCommandLineSource CommandLineSource = NoLaunchOnCommandLine.Instance;
		private ILaunchOnHostConnection HostConnection = NoLaunchOnHostConnection.Instance;
		/// <summary>The install whose device got a host route; set off the tick by the launch, closed in StopTest</summary>
		private volatile IAppInstall HostConnectionInstall = null;
		private DateTime SessionStartUtc = DateTime.MinValue;
		private readonly LaunchOnPreMergeCommandLine PreMergeCommandLine = new LaunchOnPreMergeCommandLine();
		private string LaunchOnLine = "";
		private string StartMap = "";
		private string StartMapSource = "";
		private string ExpectedMap = "";
		private UnrealLogStreamParser EditorLogParser = null;
		private EClientStage ClientStage = EClientStage.WaitingForDeploy;
		private string DoneFilePath = null;
		private string HandOffPath = null;
		private UnrealSessionRole ClientRole = null;
		private IAppInstall ClientInstall = null;
		private string ClientLookupFailure = "";
		private string UpdateTimeBefore = "";
		private string UpdateTimeAfter = "";
		private string UpdateTimeAfterLaunch = "";
		private string UnjudgedReason = "";
		private Task<ClientLaunchResult> ClientLaunch = null;
		private CancellationTokenSource ClientLaunchCancel = null;
		private DateTime ClientDeadline = DateTime.MaxValue;
		private IAppInstance ClientApp = null;
		private TestResult NodeResult = TestResult.Invalid;

		/// <summary>
		/// The platform parts (package removal, package update time, device id) are found by the client platform when the test starts
		/// </summary>
		public LaunchOn(UnrealTestContext InContext)
			: base(InContext)
		{
		}

		/// <summary>
		/// An editor that runs the Launch On test locally, and a deferred client on the target device
		/// </summary>
		public override LaunchOnConfig GetConfiguration()
		{
			if (CachedConfig != null)
			{
				return CachedConfig;
			}

			LaunchOnConfig Config = base.GetConfiguration();

			// The editor role as UE.EditorAutomation defines it (UE.Automation.cs, EditorAutomation.GetConfiguration)
			UnrealTestRole EditorRole = Config.RequireRole(Config.CookedEditor ? UnrealTargetRole.CookedEditor : UnrealTargetRole.Editor);
			EditorRole.CommandLineParams.AddRawCommandline("-NoWatchdog -stdout -CrashForUAT");
			Config.ApplyArchiveArtifactsToRole(EditorRole);

			// Keep the switch names in sync with ClientDoneFileSwitch and ClientDoneSecondsSwitch in LaunchOnTests.cpp
			string DoneFile = LaunchOnDoneFile.GetPath(Globals.TempDir, Config.SessionID);
			EditorRole.CommandLineParams.AddRawCommandline($"-LaunchOnClientDoneFile=\"{DoneFile}\" -LaunchOnClientDoneSeconds={Config.ClientDoneDeadlineSeconds}");

			// Only the path: the device is reserved after the command line is built, and the test does not log the id
			string HandOffFile = LaunchOnDeviceHandOff.GetPath(Globals.TempDir, Config.SessionID);
			EditorRole.CommandLineParams.AddRawCommandline($"-{LaunchOnDeviceHandOff.EditorSwitch}=\"{HandOffFile}\"");

			// The deferred client as UE.CookByTheBook defines it (UE.CookByTheBook.cs, SetClientRole), plus this run's id
			UnrealTestRole Client = Config.RequireRole(UnrealTargetRole.Client);
			Client.DeferredLaunch = true;
			Client.CommandLine += $" -log -ExecCmds=\"Automation SoftQuit\" -{LaunchOnCommandLine.RunIdSwitch}={Config.RunId}";

			// Otherwise the node stops waiting for the editor shortly after the client exits, before the editor reads the verdict
			Config.AllRolesExit = true;

			// Launch On's cook, stage and deploy (up to 2 h on a cold cache) plus the client run; to tune from the cold-cache preflight
			Config.MaxDuration = 3 * 60 * 60;

			return Config;
		}

		/// <summary>
		/// Rejects a build or client the test can't judge, chooses the client platform's parts, clears any earlier verdict and hand-off,
		/// then finds the deferred client's install, records the package's update time before Launch On and hands the reserved device to
		/// the editor
		/// </summary>
		public override bool StartTest(int Pass, int InNumPasses)
		{
			ResetClientState();
			LaunchOnConfig Config = GetCachedConfiguration();

			// Before the session starts: cook on the fly would add its cook server role and arguments to the deferred client, and an
			// editor-process client would only fail later, on a missing platform part
			UnrealTestRoleContext ClientContext = Context.GetRoleContext(UnrealTargetRole.Client);
			string Unsupported = LaunchOnSession.GetUnsupportedSetup(Context.BuildInfo.IsCookOnTheFly, ClientContext.Type, ClientContext.Configuration);
			if (Unsupported.Length > 0)
			{
				ReportInterrupt("{Reason}", Unsupported);
				return false;
			}

			if (!SelectPlatformParts(Config))
			{
				return false;
			}

			DoneFilePath = LaunchOnDoneFile.GetPath(Globals.TempDir, Config.SessionID);
			LaunchOnDoneFile.Delete(DoneFilePath);
			HandOffPath = LaunchOnDeviceHandOff.GetPath(Globals.TempDir, Config.SessionID);
			LaunchOnDeviceHandOff.Delete(HandOffPath);

			// Launch On stages its command line after this, so an older staged file is an earlier run's
			SessionStartUtc = DateTime.UtcNow;
			if (!base.StartTest(Pass, InNumPasses))
			{
				return false;
			}

			FindDeferredClient();
			return true;
		}

		/// <inheritdoc/>
		public override bool RestartTest()
		{
			// A retry needs a fresh editor: the Zen server the client reads from dies with it
			SettleClientLaunch();
			ResetClientState();
			if (DoneFilePath != null)
			{
				LaunchOnDoneFile.Delete(DoneFilePath);
			}
			if (HandOffPath != null)
			{
				LaunchOnDeviceHandOff.Delete(HandOffPath);
			}

			SessionStartUtc = DateTime.UtcNow;
			if (!base.RestartTest())
			{
				return false;
			}

			// The new session has its own deferred client and install
			FindDeferredClient();
			return true;
		}

		/// <summary>
		/// Chooses the client platform's package verifier (-PackageVerifier=, as UE.PackagedSmokeTest does), package update time reader and
		/// device id source, and the map the client must load. A part that can't be chosen is a setup problem: an interrupt, and the test
		/// does not start.
		/// </summary>
		private bool SelectPlatformParts(LaunchOnConfig Config)
		{
			UnrealTargetPlatform ClientPlatform = Context.GetRoleContext(UnrealTargetRole.Client).Platform;
			try
			{
				string[] VerifierArguments = LaunchOnPackageRemoval.WithPackageHost(Context.TestParams.AllArguments, BuildHostPlatform.Current.Platform);
				PackageVerifier = LaunchOnPackageRemoval.SelectVerifier(PackageVerifiers.FindAll(), ClientPlatform, Config.PackageVerifier, VerifierArguments);
				Log.Info("Package verifier: {Name} for {Platform}", PackageVerifier.Name, ClientPlatform);
			}
			catch (PackageVerifierException Ex)
			{
				ReportInterrupt("UE.LaunchOn can't remove the package after the run: {Message}", Ex.Message);
				return false;
			}

			try
			{
				UpdateTimeReader = LaunchOnPackageUpdateTimes.Select(LaunchOnPackageUpdateTimes.FindAll(), ClientPlatform);
				DeviceIdSource = LaunchOnDeviceIdSources.Select(LaunchOnDeviceIdSources.FindAll(), ClientPlatform);
				CommandLineSource = LaunchOnCommandLineSources.Select(LaunchOnCommandLineSources.FindAll(), ClientPlatform);
				HostConnection = LaunchOnHostConnections.Select(LaunchOnHostConnections.FindAll(), ClientPlatform);
			}
			catch (LaunchOnException Ex)
			{
				ReportInterrupt("{Reason}", Ex.Message);
				return false;
			}

			// A fallback part fails closed only after the install and the editor start, so a platform without its parts stops here
			string Missing = LaunchOnSession.GetMissingPlatformParts(UpdateTimeReader, DeviceIdSource, CommandLineSource, ClientPlatform);
			if (Missing.Length > 0)
			{
				ReportInterrupt("{Reason}", Missing);
				return false;
			}

			// Launch On's staged map replaces this one at launch unless -ExpectedMap was given (LaunchOnStagedCommandLine.ChooseExpectedMap)
			(string ChosenMap, string Source) = PackagedSmokeTestRules.ChooseExpectedMap(Config.ExpectedMap, Config.RequireRole(UnrealTargetRole.Client).MapOverride, Config.Map);
			StartMap = ChosenMap ?? "";
			StartMapSource = Source ?? "";
			if (ChosenMap != null)
			{
				Log.Info("ExpectedMap before Launch On: {Map} (from {Source}); a map in Launch On's staged line replaces it unless -ExpectedMap was given", ChosenMap, Source);
			}
			else
			{
				Log.Info("ExpectedMap: not set before Launch On; taken from Launch On's staged line at launch");
			}
			return true;
		}

		/// <summary>
		/// Finds the deferred client's install in the running session, records the package's update time before Launch On and writes the
		/// reserved device's id to the hand-off file. A failure is kept for the first tick, where the test can complete; its reason never
		/// carries the id.
		/// </summary>
		private void FindDeferredClient()
		{
			if (LaunchOnSession.TryFindDeferredClient(TestInstance, out ClientRole, out ClientInstall, out string Reason))
			{
				try
				{
					UpdateTimeBefore = UpdateTimeReader.ReadPackageUpdateTime(ClientInstall) ?? "";
					Log.Info("Package update time before Launch On: '{Time}'", UpdateTimeBefore);
				}
				catch (LaunchOnException Ex)
				{
					// Reported on the first tick, where the test can complete
					ClientInstall = null;
					ClientLookupFailure = $"The package update time could not be read before Launch On: {Ex.Message}";
					return;
				}

				if (!HandOffReservedDevice(out string HandOffFailure))
				{
					ClientInstall = null;
					ClientLookupFailure = HandOffFailure;
				}
			}
			else
			{
				// Reported on the first tick, where the test can complete
				ClientLookupFailure = Reason;
			}
		}

		/// <summary>
		/// Writes the id of the client's reserved device to the hand-off file the editor test reads. The test does not log the id; the
		/// editor's own log may still show it (Launch On logs its device id).
		/// </summary>
		private bool HandOffReservedDevice(out string Failure)
		{
			string DeviceId;
			try
			{
				DeviceId = DeviceIdSource.ReadDeviceId(ClientInstall.Device);
			}
			catch (LaunchOnException Ex)
			{
				Failure = $"The reserved device could not be handed to the editor: {Ex.Message}";
				return false;
			}

			if (string.IsNullOrWhiteSpace(DeviceId))
			{
				Failure = $"The reserved device could not be handed to the editor: {DeviceIdSource.GetType().Name} returned no id";
				return false;
			}

			if (!LaunchOnDeviceHandOff.TryWrite(HandOffPath, DeviceId, out Failure))
			{
				return false;
			}

			Log.Info("Reserved device handed to the editor through {Path}", HandOffPath);
			Failure = "";
			return true;
		}

		/// <summary>
		/// The editor's automation tick, then the client's stage. Nothing here blocks: the device calls of the launch run in a task that
		/// each tick only polls. While that task runs, the base tick is skipped: the launch changes the session's roles, which the base
		/// tick reads.
		/// </summary>
		public override void TickTest()
		{
			if (ClientStage == EClientStage.Launching && GetTestStatus() != TestStatus.Complete)
			{
				PollClientLaunch();
				return;
			}

			base.TickTest();

			if (GetTestStatus() == TestStatus.Complete || ClientStage == EClientStage.Judged)
			{
				return;
			}

			if (ClientInstall == null)
			{
				EndWithInterrupt(ClientLookupFailure);
				return;
			}

			switch (ClientStage)
			{
				case EClientStage.WaitingForDeploy:
					if (HasEditorDeployed())
					{
						StartClientLaunch();
					}
					break;

				case EClientStage.Running:
					PollClientRun();
					break;
			}
		}

		/// <summary>
		/// Settles the client launch and fails a client that was never judged: an interrupt while the launch was in flight; otherwise a
		/// failure only when the roles' results pass (OnRoleResultsSettled), so an infrastructure interrupt keeps its result. Then the base
		/// teardown, which runs even if this part throws: roles killed, artifacts saved, the package removal check (OnRoleResultsSettled),
		/// the report.
		/// </summary>
		public override void StopTest(StopReason InReason)
		{
			try
			{
				EClientStage StageAtStop = ClientStage;
				SettleClientLaunch();

				if (StageAtStop != EClientStage.Judged && NodeResult == TestResult.Invalid)
				{
					string Reason = $"The test stopped ({InReason}) before the client was judged (stage {StageAtStop})";
					if (StageAtStop == EClientStage.Launching)
					{
						RecordResult(TestResult.OperationalException, Reason);
					}
					else
					{
						UnjudgedReason = Reason;
					}
					WriteFailVerdict(Reason);
				}
			}
			finally
			{
				try
				{
					CloseHostConnection();
					base.StopTest(InReason);
				}
				finally
				{
					// The id stays on the agent no longer than the editor that reads it
					if (HandOffPath != null)
					{
						LaunchOnDeviceHandOff.Delete(HandOffPath);
					}
				}
			}
		}

		/// <summary>
		/// The failure of a client never judged and the package removal check, after the roles were shut down and the base reconciled the
		/// result, and before the report is created, so their results reach the report
		/// </summary>
		protected override void OnRoleResultsSettled()
		{
			base.OnRoleResultsSettled();

			// A client never judged fails only a test the roles' results passed; an infrastructure interrupt keeps its result
			if (UnjudgedReason.Length > 0)
			{
				if (GetTestResult() == TestResult.Passed)
				{
					RecordSettledResult(TestResult.Failed, UnjudgedReason);
				}
				else
				{
					Log.Info("{Reason}; the test keeps its {Result} result", UnjudgedReason, GetTestResult());
				}
			}

			// The session installs once and reuses the install on later passes unless each one reinstalls, as for UE.PackagedSmokeTest
			if (ClientInstall == null || PackageVerifier == null
				|| !PackagedSmokeTestRules.ShouldRemovePackage(GetCurrentPass(), GetNumPasses(), UnrealApp != null && UnrealApp.ReinstallPerPass))
			{
				return;
			}

			// A check that can't run, returns no findings or throws is an interrupt, never an exception out of teardown
			IAppInstall Install = ClientInstall;
			PackagedSmokeTestRules.RunPackageCheck(LaunchOnPackageRemoval.CreateCheck(PackageVerifier, () => Install, ReportRemoval),
				Reason => RecordSettledResult(TestResult.OperationalException, Reason));
		}

		/// <summary>
		/// Reports a failure or interrupt found after the base cached the result, and sets the result explicitly, as UE.PackagedSmokeTest
		/// does for its package checks: a failure fails a passed or interrupted test, an interrupt replaces only a pass. SetTestResult,
		/// not SetUnrealTestResult, which throws when the test was stopped before it completed (MaxDuration).
		/// </summary>
		private void RecordSettledResult(TestResult Result, string Reason)
		{
			TestResult Current = GetTestResult();
			TestResult Settled = Result == TestResult.OperationalException
				? (Current == TestResult.Passed ? TestResult.OperationalException : Current)
				: PackagedSmokeTestRules.GetResultAfterPackageFailure(Current);

			RecordResult(Result, Reason);
			NodeResult = Settled;
			SetTestResult(Settled);
		}

		/// <summary>Reports the removal check's messages: failures fail the test, warnings go to the report, the rest to the log</summary>
		private void ReportRemoval(PackageCheckResult Result)
		{
			foreach (PackageCheckMessage Message in Result.Messages.Where(Message => Message.Severity != PackageCheckSeverity.Failure))
			{
				object[] Args = Message.Args.Select(Arg => Arg is string Text ? PackagedSmokeTestRules.Redact(Text) : Arg).ToArray();
				if (Message.Severity == PackageCheckSeverity.Warning)
				{
					ReportWarning(Message.Format, Args);
				}
				else
				{
					Log.Info(Message.Format, Args);
				}
			}

			LaunchOnCheckResult Removal = LaunchOnPackageRemoval.ToCheckResult(Result);
			if (!Removal.bPassed)
			{
				RecordSettledResult(TestResult.Failed, PackagedSmokeTestRules.Redact(Removal.Reason));
			}
		}

		/// <summary>
		/// Waits a bounded time for a launch task still in flight, so teardown doesn't race the session change it makes, and kills a
		/// client it launched that the node never took over
		/// </summary>
		private void SettleClientLaunch()
		{
			ClientLaunchCancel?.Cancel();
			if (ClientLaunch == null)
			{
				return;
			}

			try
			{
				if (!ClientLaunch.Wait(TimeSpan.FromSeconds(ClientLaunchSettleSeconds)))
				{
					Log.Info("The deferred client launch is still running after {Seconds} s; teardown goes on without it, and a client it launches later is killed", ClientLaunchSettleSeconds);
					LaunchOnSession.KillOnceLaunched(ClientLaunch.ContinueWith(Launch => Launch.Result?.Instance, TaskContinuationOptions.OnlyOnRanToCompletion));
					return;
				}
			}
			catch (AggregateException)
			{
				// A failed or cancelled launch left no client to kill; PollClientLaunch reports why
				return;
			}

			IAppInstance Orphan = ClientLaunch.Result?.Instance;
			if (Orphan != null && ClientApp == null && !Orphan.HasExited)
			{
				Log.Info("Killing the deferred client launched after the node stopped waiting for it");
				Orphan.Kill();
			}
		}

		/// <summary>A failure or interrupt the node recorded outranks what the roles' results say</summary>
		protected override TestResult GetUnrealTestResult()
		{
			return NodeResult != TestResult.Invalid ? NodeResult : base.GetUnrealTestResult();
		}

		/// <summary>Closes the host route the launch opened, once; never raises</summary>
		private void CloseHostConnection()
		{
			IAppInstall Install = HostConnectionInstall;
			HostConnectionInstall = null;
			if (Install != null)
			{
				try
				{
					HostConnection.Close(Install);
				}
				catch (Exception Ex)
				{
					Log.Info("The host connection could not be closed: {Type}", Ex.GetType().Name);
				}
			}
		}

		private void ResetClientState()
		{
			ClientLaunchCancel?.Cancel();
			ClientLaunchCancel?.Dispose();
			ClientLaunchCancel = null;
			ClientLaunch = null;
			EditorLogParser = null;
			ClientStage = EClientStage.WaitingForDeploy;
			ClientRole = null;
			ClientInstall = null;
			ClientLookupFailure = "";
			UpdateTimeBefore = "";
			UpdateTimeAfter = "";
			UpdateTimeAfterLaunch = "";
			LaunchOnLine = "";
			ExpectedMap = "";
			UnjudgedReason = "";
			ClientDeadline = DateTime.MaxValue;
			ClientApp = null;
			NodeResult = TestResult.Invalid;
		}

		private bool HasEditorDeployed()
		{
			IAppInstance EditorApp = TestInstance.EditorApp;
			if (EditorApp == null)
			{
				return false;
			}

			// Its own parser: the base class's reader is private. Each read keeps only the new lines.
			if (EditorLogParser == null)
			{
				EditorLogParser = new UnrealLogStreamParser(EditorApp.GetLogBufferReader());
			}
			EditorLogParser.ReadStream();
			return EditorLogParser.GetLogLinesContaining(DeployedLine).Any();
		}

		private void StartClientLaunch()
		{
			LaunchOnConfig Config = GetCachedConfiguration();
			ClientLaunchInputs Inputs = new ClientLaunchInputs
			{
				Instance = TestInstance,
				Role = ClientRole,
				Install = ClientInstall,
				SnapshotPath = Path.Combine(ArtifactPath, "LaunchOn", "LaunchOnCommandLine.txt"),
				ProjectDirectory = Context.BuildInfo.ProjectPath?.Directory.FullName,
				NotBeforeUtc = SessionStartUtc,
				ExpectedMapArgument = Config.ExpectedMap,
				StartMap = StartMap,
				StartMapSource = StartMapSource,
			};

			// The session keeps the role's configuration across passes, so each launch merges into a copy of the command line it had
			// before the first merge
			try
			{
				Inputs.AppConfig = LaunchOnSession.GetInstallConfig(UnrealApp, ClientRole);
				Inputs.PreMergeCommandLine = PreMergeCommandLine.Capture(Inputs.AppConfig);
			}
			catch (LaunchOnException Ex)
			{
				EndWithInterrupt(Ex.Message);
				return;
			}

			ClientLaunchCancel = new CancellationTokenSource();
			CancellationToken Token = ClientLaunchCancel.Token;
			ClientDeadline = DateTime.Now.AddSeconds(Config.ClientLaunchTimeoutSeconds);
			ClientStage = EClientStage.Launching;
			Log.Info("Launch On deployed; launching the deferred client {Role} (deadline {Seconds} s, ClientLaunchTimeoutSeconds)", Inputs.Role, Config.ClientLaunchTimeoutSeconds);

			ClientLaunch = Task.Run(() => LaunchClient(Inputs, Token), Token);
		}

		/// <summary>
		/// Runs off the tick: the update time after Launch On, Launch On's staged command line added to the one the session launches the
		/// client with (both kept as an artifact) and the map the client must load, the deferred launch (CookHelpers.TryLaunchDeferredRole
		/// does the same launch, without returning the instance), then the update time after the launch, which shows a launch that
		/// installed again. A missing, stale or ambiguous staged command line, or a staged map -ExpectedMap contradicts, is returned as a
		/// failure and the client is not launched, so it never runs without Launch On's arguments.
		/// </summary>
		private ClientLaunchResult LaunchClient(ClientLaunchInputs Inputs, CancellationToken Token)
		{
			ClientLaunchResult Result = new ClientLaunchResult();
			Result.UpdateTimeAfter = UpdateTimeReader.ReadPackageUpdateTime(Inputs.Install) ?? "";
			Token.ThrowIfCancellationRequested();

			// A setup problem, not Launch On's behaviour: raised, so the test ends as an interrupt
			if (string.IsNullOrEmpty(Inputs.ProjectDirectory))
			{
				throw new LaunchOnException("UE.LaunchOn can't find Launch On's staged command line: the build has no project path, so there is no project Saved/StagedBuilds directory");
			}

			// Launch On's run step is cancelled after deploy (LaunchOnTests.cpp), so the node launches the client with Launch On's
			// command line, then Gauntlet's switches. The session pushes this config's command line when it launches the role.
			try
			{
				Result.LaunchOnLine = CommandLineSource.ReadStagedCommandLine(Inputs.ProjectDirectory, Inputs.NotBeforeUtc);
				(string Map, string Source) = LaunchOnStagedCommandLine.ChooseExpectedMap(Inputs.ExpectedMapArgument, Inputs.StartMap, Inputs.StartMapSource, Result.LaunchOnLine);
				Result.ExpectedMap = Map ?? "";
				Result.ExpectedMapSource = Source ?? "";
			}
			catch (LaunchOnException Ex) when (CommandLineSource is not NoLaunchOnCommandLine)
			{
				// Launch On reported the deploy done, so a staged line the node can't use is a test failure, not an interrupt
				Result.StagedLineFailure = Ex.Message;
				return Result;
			}

			LaunchOnStagedCommandLine.MergeInto(Inputs.AppConfig, Inputs.PreMergeCommandLine, Result.LaunchOnLine);
			string CommandLine = Inputs.AppConfig.CommandLine ?? "";
			// The artifact is a local file and keeps the full lines on purpose; messages name switches only
			Directory.CreateDirectory(Path.GetDirectoryName(Inputs.SnapshotPath));
			File.WriteAllText(Inputs.SnapshotPath, $"Launch On command line: {Result.LaunchOnLine}\nClient command line: {CommandLine}\n");
			Token.ThrowIfCancellationRequested();

			// A -zenstore client reads its content from the host's Zen server; without the route it exits before engine init. Raised as
			// an interrupt: the route is the farm's setup, not Launch On's behaviour.
			HostConnectionInstall = Inputs.Install;
			HostConnection.Open(Inputs.Install);
			Token.ThrowIfCancellationRequested();

			if (!Inputs.Instance.LaunchDeferredRole(Inputs.Role, out UnrealSessionInstance.RoleInstance Launched) || Launched?.AppInstance == null)
			{
				throw new LaunchOnException($"The session could not launch the deferred client {Inputs.Role} on {Inputs.Install.Device}");
			}
			Result.Instance = Launched.AppInstance;

			// Not raised: the instance must reach the node, and the guard fails an unread time
			try
			{
				Result.UpdateTimeAfterLaunch = UpdateTimeReader.ReadPackageUpdateTime(Inputs.Install) ?? "";
			}
			catch (LaunchOnException Ex)
			{
				Log.Info("The package update time could not be read after the client launch: {Message}", Ex.Message);
			}
			return Result;
		}

		private void PollClientLaunch()
		{
			if (!ClientLaunch.IsCompleted)
			{
				if (DateTime.Now > ClientDeadline)
				{
					ClientLaunchCancel.Cancel();
					EndWithInterrupt($"The deferred client did not launch within {GetCachedConfiguration().ClientLaunchTimeoutSeconds} s (ClientLaunchTimeoutSeconds)");
				}
				return;
			}

			if (ClientLaunch.IsFaulted || ClientLaunch.IsCanceled)
			{
				Exception Error = ClientLaunch.Exception?.GetBaseException();
				EndWithInterrupt($"The deferred client could not be launched: {Error?.Message ?? "the launch was cancelled"}");
				return;
			}

			if (ClientLaunch.Result.StagedLineFailure.Length > 0)
			{
				// Launch On's behaviour after a deploy it reported done: a failure, and the client was never launched
				string Reason = $"Launch On client failed:\nLaunch On's staged command line can't be used, so the client was not launched: {ClientLaunch.Result.StagedLineFailure}";
				ClientStage = EClientStage.Judged;
				RecordResult(TestResult.Failed, Reason);
				WriteFailVerdict(Reason);
				MarkTestComplete();
				return;
			}

			ClientApp = ClientLaunch.Result.Instance;
			UpdateTimeAfter = ClientLaunch.Result.UpdateTimeAfter;
			UpdateTimeAfterLaunch = ClientLaunch.Result.UpdateTimeAfterLaunch;
			LaunchOnLine = ClientLaunch.Result.LaunchOnLine;
			ExpectedMap = ClientLaunch.Result.ExpectedMap;
			if (ExpectedMap.Length > 0)
			{
				Log.Info("ExpectedMap: {Map} (from {Source})", ExpectedMap, ClientLaunch.Result.ExpectedMapSource);
			}
			else
			{
				ReportWarning("ExpectedMap: not set, the client has no launch map and Launch On staged none; any map load counts. Pass -ExpectedMap to check the map.");
			}
			ClientDeadline = DateTime.Now.AddSeconds(GetCachedConfiguration().ClientRunTimeoutSeconds);
			ClientStage = EClientStage.Running;
			Log.Info("Deferred client launched; waiting up to {Seconds} s for it to exit (ClientRunTimeoutSeconds)", GetCachedConfiguration().ClientRunTimeoutSeconds);
		}

		private void PollClientRun()
		{
			if (!ClientApp.HasExited)
			{
				if (DateTime.Now > ClientDeadline)
				{
					// Teardown kills the client; the editor gets the FAIL verdict first
					JudgeClient($"The client did not exit within {GetCachedConfiguration().ClientRunTimeoutSeconds} s (ClientRunTimeoutSeconds)");
					MarkTestComplete();
				}
				return;
			}

			JudgeClient(null);
		}

		/// <summary>
		/// Client verdict: the boot check (the same on every platform: map loaded, clean exit as this node classifies any role's exit), the
		/// wrong-build guard and any run problem, written to the done file. A Fail is also a test failure, since the hub result comes from
		/// the editor's report.
		/// </summary>
		private void JudgeClient(string RunProblem)
		{
			string ClientLog = ClientApp.StdOut ?? "";
			LaunchOnCheckResult Boot = RunProblem != null ? LaunchOnCheckResult.Fail(RunProblem) : LaunchOnClientBoot.Judge(GetClientRun(ClientLog));

			LaunchOnBuildEvidence Evidence = new LaunchOnBuildEvidence
			{
				LastUpdateBefore = UpdateTimeBefore,
				LastUpdateAfter = UpdateTimeAfter,
				LastUpdateAfterLaunch = UpdateTimeAfterLaunch,
				ClientLog = ClientLog,
				RunId = GetCachedConfiguration().RunId,
			};

			// A client that ran without Launch On's arguments is the wrong run, judged with the build guard's reasons
			List<string> GuardReasons = LaunchOnBuildGuard.Evaluate(Evidence).ToList();
			LaunchOnCheckResult CommandLineCheck = LaunchOnStagedCommandLine.CheckClientCommandLine(ClientLog, LaunchOnLine);
			if (!CommandLineCheck.bPassed)
			{
				GuardReasons.Add(CommandLineCheck.Reason);
			}

			LaunchOnClientVerdict Verdict = LaunchOnClientVerdicts.Decide(Boot, GuardReasons, out string Reason);
			ClientStage = EClientStage.Judged;
			if (Verdict != LaunchOnClientVerdict.Pass)
			{
				RecordResult(TestResult.Failed, $"Launch On client failed:\n{Reason}");
			}

			if (!WriteVerdict(Verdict, Reason))
			{
				// The editor would wait for a verdict that never comes
				MarkTestComplete();
			}
			else if (Verdict == LaunchOnClientVerdict.Pass)
			{
				Log.Info("Launch On client passed; verdict written to {Path}", DoneFilePath);
			}
		}

		/// <summary>
		/// What the boot check reads: the client's log, the expected map, and the client's exit classified as the node classifies any
		/// role's at the end of the test (GetExitCodeAndReason), read now because the editor waits for the verdict
		/// </summary>
		private LaunchOnClientRun GetClientRun(string ClientLog)
		{
			using UnrealLogParser Parser = new UnrealLogParser(ClientLog);
			UnrealLog Summary = Parser.GetSummary();
			UnrealRoleArtifacts Artifacts = new UnrealRoleArtifacts(ClientRole, ClientApp, ClientApp.ArtifactPath, "");
			UnrealProcessResult ExitResult = GetExitCodeAndReason(StopReason.Completed, Summary, Artifacts, out string ExitReason, out int ExitCode);
			return new LaunchOnClientRun
			{
				ClientLog = ClientLog,
				ExpectedMap = ExpectedMap,
				ExitResult = ExitResult,
				ExitReason = ExitReason,
				ExitCode = ExitCode,
				bWasKilled = ClientApp.WasKilled,
				ProcessExitCode = ExitCodeSource.GetProcessExitCode(ClientApp),
			};
		}

		/// <summary>The test can't go on for a reason that is not Launch On's behaviour: the editor gets a FAIL verdict and the test ends</summary>
		private void EndWithInterrupt(string Reason)
		{
			// A FAIL verdict needs a reason; a lookup that gave none must not crash the tick
			if (string.IsNullOrWhiteSpace(Reason))
			{
				Reason = $"The test can't go on (stage {ClientStage}, no reason was given)";
			}
			ClientStage = EClientStage.Judged;
			RecordResult(TestResult.OperationalException, Reason);
			WriteFailVerdict(Reason);
			MarkTestComplete();
		}

		private void WriteFailVerdict(string Reason)
		{
			WriteVerdict(LaunchOnClientVerdict.Fail, Reason);
		}

		/// <summary>Hands the verdict to the editor test; a file system error is recorded as an interrupt, never raised</summary>
		private bool WriteVerdict(LaunchOnClientVerdict Verdict, string Reason)
		{
			if (DoneFilePath == null)
			{
				return false;
			}

			if (!LaunchOnDoneFile.TryWrite(DoneFilePath, Verdict, Reason, out string Error))
			{
				RecordResult(TestResult.OperationalException, $"The client verdict could not be handed to the editor test: {Error}");
				return false;
			}
			return true;
		}

		/// <summary>
		/// Keeps the first failure as the node's result (GetUnrealTestResult) and reports the event. The Reporter also turns a test
		/// already complete as Passed into a failure.
		/// </summary>
		private void RecordResult(TestResult Result, string Reason)
		{
			if (NodeResult == TestResult.Invalid)
			{
				NodeResult = Result;
			}

			if (Result == TestResult.OperationalException)
			{
				ReportInterrupt("{Reason}", Reason);
			}
			else
			{
				ReportFailure("{Reason}", Reason);
			}
		}
	}
}
