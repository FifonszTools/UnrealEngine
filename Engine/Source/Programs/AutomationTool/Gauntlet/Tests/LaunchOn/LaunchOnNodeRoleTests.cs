// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Reflection;
using Gauntlet.Tests.BuildSource;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UE;
using UnrealBuildTool;

namespace Gauntlet.Tests.LaunchOn
{
	/// <summary>
	/// The roles UE.LaunchOn asks for and how its config treats them, on the fake build source (no session, no device): an editor that
	/// runs its test locally, and a deferred client that stays out of the automation session until the node launches it
	/// </summary>
	[TestClass]
	[DoNotParallelize]
	public sealed class LaunchOnNodeRoleTests
	{
		private const string TestName = "Editor.LaunchOn";
		private const string LocalRun = "RunTest " + TestName + ";Quit;";
		private const string RemoteSession = "StartRemoteSession";
		private const string SoftQuit = "-ExecCmds=\"Automation SoftQuit\"";

		// UAT sets it at startup and the base arguments read it; a test host never starts UAT
		private static readonly FieldInfo IsBuildMachineField = typeof(AutomationTool.Automation).GetField("bIsBuildMachine", BindingFlags.NonPublic | BindingFlags.Static)!;

		BuildTestEnvironment Environment = null!;
		object? SavedIsBuildMachine;

		[TestInitialize]
		public void Setup()
		{
			Environment = new BuildTestEnvironment("-RunTest=" + TestName);
			Assert.IsNotNull(IsBuildMachineField, "AutomationTool.Automation.bIsBuildMachine not found");
			SavedIsBuildMachine = IsBuildMachineField.GetValue(null);
			IsBuildMachineField.SetValue(null, (bool?)false);
		}

		[TestCleanup]
		public void Cleanup()
		{
			IsBuildMachineField.SetValue(null, SavedIsBuildMachine);
			Environment.Dispose();
		}

		/// <summary>An editor and a client on this host, from the fake build source</summary>
		private static UnrealTestContext CreateContext()
		{
			UnrealBuildSource Source = BuildTestEnvironment.CreateSource(
				BuildTestEnvironment.MakeBuild(BuildTestEnvironment.Host, UnrealTargetRole.Editor),
				BuildTestEnvironment.MakeBuild(BuildTestEnvironment.Host, UnrealTargetRole.Client));
			Dictionary<UnrealTargetRole, UnrealTestRoleContext> Roles = new Dictionary<UnrealTargetRole, UnrealTestRoleContext>
			{
				[UnrealTargetRole.Editor] = new UnrealTestRoleContext
				{
					Type = UnrealTargetRole.Editor,
					Platform = BuildTestEnvironment.Host,
					Configuration = UnrealTargetConfiguration.Development,
				},
				[UnrealTargetRole.Client] = new UnrealTestRoleContext
				{
					Type = UnrealTargetRole.Client,
					Platform = BuildTestEnvironment.Host,
					Configuration = UnrealTargetConfiguration.Development,
				},
			};
			return new UnrealTestContext(Source, Roles, new UnrealTestOptions());
		}

		/// <summary>The node never starts; its Dispose and finalizer run session cleanup that needs a UAT environment</summary>
		private static UE.LaunchOn CreateNode()
		{
			UE.LaunchOn Node = new UE.LaunchOn(CreateContext());
			GC.SuppressFinalize(Node);
			return Node;
		}

		private static UnrealSessionRole Editor()
		{
			return new UnrealSessionRole(UnrealTargetRole.Editor, BuildTestEnvironment.Host, UnrealTargetConfiguration.Development);
		}

		private static UnrealSessionRole Client(bool bDeferred)
		{
			return new UnrealSessionRole(UnrealTargetRole.Client, BuildTestEnvironment.Host, UnrealTargetConfiguration.Development)
			{
				DeferredLaunch = bDeferred,
			};
		}

		private static string Apply(AutomationTestConfig Config, UnrealSessionRole Role, params UnrealSessionRole[] OtherRoles)
		{
			Config.RunTest = TestName;
			UnrealAppConfig AppConfig = new UnrealAppConfig
			{
				ProcessType = Role.RoleType,
				Platform = Role.Platform,
			};
			Config.ApplyToConfig(AppConfig, Role, OtherRoles);
			return AppConfig.CommandLine;
		}

		private static string RoleCommandLine(LaunchOnConfig Config, UnrealTargetRole Role)
		{
			return Config.RequireRole(Role).CommandLineParams.GenerateFullCommandLine();
		}

		[TestMethod]
		public void GetConfiguration_ClientIsDeferred()
		{
			LaunchOnConfig Config = CreateNode().GetConfiguration();
			UnrealTestRole ClientRole = Config.RequireRole(UnrealTargetRole.Client);
			Assert.IsTrue(ClientRole.DeferredLaunch, "The client must wait for Launch On to deploy");
			Assert.IsFalse(ClientRole.InstallOnly, "The node launches the client, so it must not be install-only");
		}

		[TestMethod]
		public void GetConfiguration_ClientSoftQuitsAndCarriesTheRunId()
		{
			LaunchOnConfig Config = CreateNode().GetConfiguration();
			UnrealTestRole ClientRole = Config.RequireRole(UnrealTargetRole.Client);
			StringAssert.Contains(ClientRole.CommandLine, SoftQuit);
			StringAssert.Contains(ClientRole.CommandLine, "-log");
			StringAssert.Contains(ClientRole.CommandLine, $"-{LaunchOnCommandLine.RunIdSwitch}={Config.RunId}");
		}

		[TestMethod]
		public void GetConfiguration_EditorHasEditorAutomationArgumentsAndTheDoneFile()
		{
			LaunchOnConfig Config = CreateNode().GetConfiguration();
			string CommandLine = RoleCommandLine(Config, UnrealTargetRole.Editor);
			StringAssert.Contains(CommandLine, "-NoWatchdog");
			StringAssert.Contains(CommandLine, "-CrashForUAT");
			StringAssert.Contains(CommandLine, "-LaunchOnClientDoneFile=");
			StringAssert.Contains(CommandLine, Config.SessionID);
			StringAssert.Contains(CommandLine, "-LaunchOnClientDoneSeconds=" + Config.ClientDoneDeadlineSeconds);
		}

		[TestMethod]
		public void GetConfiguration_EditorGetsThisSessionsDeviceHandOffPath()
		{
			// The path, never the id: the command line is logged, and the id is written to the file only after reservation
			LaunchOnConfig Config = CreateNode().GetConfiguration();
			string CommandLine = RoleCommandLine(Config, UnrealTargetRole.Editor);
			string HandOff = LaunchOnDeviceHandOff.GetPath(Globals.TempDir, Config.SessionID);
			StringAssert.Contains(CommandLine, $"-{LaunchOnDeviceHandOff.EditorSwitch}=\"{HandOff}\"");
		}

		[TestMethod]
		public void GetConfiguration_PackageVerifierAndExpectedMapDefaultToNone()
		{
			// Unset: the client platform picks the verifier, and the client's launch map is expected
			LaunchOnConfig Config = CreateNode().GetConfiguration();
			Assert.AreEqual("", Config.PackageVerifier);
			Assert.AreEqual("", Config.ExpectedMap);
		}

		[TestMethod]
		public void GetConfiguration_WaitsForAllRolesAndSetsItsOwnMaxDuration()
		{
			LaunchOnConfig Config = CreateNode().GetConfiguration();
			Assert.IsTrue(Config.AllRolesExit, "The node must not stop waiting for the editor once the client exits");
			Assert.AreEqual(3 * 60 * 60, Config.MaxDuration, 0.1, "MaxDuration must be set explicitly, never the 600 s default");
		}

		[TestMethod]
		public void GetConfiguration_DeadlinesAreOrdered()
		{
			// One deadline per fact, each under its parent: the editor's launcher wait plus the client launch and run fit inside the done-file
			// wait, which leaves MaxDuration a margin for install and editor startup
			LaunchOnConfig Config = CreateNode().GetConfiguration();
			int ClientPath = LaunchOnConfig.EditorLauncherWaitSeconds + Config.ClientLaunchTimeoutSeconds + Config.ClientRunTimeoutSeconds;
			Assert.IsTrue(ClientPath < Config.ClientDoneDeadlineSeconds, $"{ClientPath} s of launcher wait, launch and run vs a {Config.ClientDoneDeadlineSeconds} s done deadline");
			Assert.IsTrue(Config.ClientDoneDeadlineSeconds < Config.MaxDuration);
		}

		[TestMethod]
		public void Config_EditorWithDeferredClient_RunsTestsLocally()
		{
			string CommandLine = Apply(new LaunchOnConfig(), Editor(), Client(bDeferred: true));
			StringAssert.Contains(CommandLine, LocalRun);
			Assert.IsFalse(CommandLine.Contains(RemoteSession), "Unexpected remote session in: " + CommandLine);
		}

		[TestMethod]
		public void Config_DeferredClient_GetsNoAutomationWorkerArguments()
		{
			string CommandLine = Apply(new LaunchOnConfig(), Client(bDeferred: true), Editor());
			foreach (string Argument in new[] { "-messaging", "-sessionid", "TcpMessagingConnect", "Automation List" })
			{
				Assert.IsFalse(CommandLine.Contains(Argument, StringComparison.OrdinalIgnoreCase), $"Unexpected {Argument} in: {CommandLine}");
			}
		}

		[TestMethod]
		public void Config_ClientThatIsNotDeferred_StillJoinsTheSession()
		{
			// Only the deferred client is left out; a client launched with the session would still be a remote worker
			StringAssert.Contains(Apply(new LaunchOnConfig(), Editor(), Client(bDeferred: false)), RemoteSession);
		}

		[TestMethod]
		public void CrossBoundaryValues_MatchTheEditorTest()
		{
			// The editor test can't share code with the node; these values are mirrored in LaunchOnTests.cpp (UE::LaunchOnTests)
			Assert.AreEqual("LaunchOn: deployed to", UE.LaunchOn.DeployedLine, "DeployedLine must stay a prefix of the editor test's DeployedLine");
			Assert.AreEqual(2 * 60 * 60, LaunchOnConfig.EditorLauncherWaitSeconds, "LauncherTimeoutSeconds");
			Assert.AreEqual("LaunchOnReservedDeviceFile", LaunchOnDeviceHandOff.EditorSwitch, "ReservedDeviceFileSwitch");
			string CommandLine = RoleCommandLine(CreateNode().GetConfiguration(), UnrealTargetRole.Editor);
			StringAssert.Contains(CommandLine, "-LaunchOnClientDoneFile=", "ClientDoneFileSwitch");
			StringAssert.Contains(CommandLine, "-LaunchOnClientDoneSeconds=", "ClientDoneSecondsSwitch");
		}

		/// <summary>
		/// Runs the node's OnRoleResultsSettled after the base cached Result, with a client never judged. The Reporter is pointed at no
		/// node, so only the node itself can change the result.
		/// </summary>
		private static TestResult SettleWithUnjudgedClient(TestResult Result)
		{
			UE.LaunchOn Node = CreateNode();
			typeof(BaseTest).GetMethod("MarkTestComplete", BindingFlags.NonPublic | BindingFlags.Instance)!.Invoke(Node, null);
			Node.SetTestResult(Result);
			typeof(UE.LaunchOn).GetField("UnjudgedReason", BindingFlags.NonPublic | BindingFlags.Instance)!.SetValue(Node, "The test stopped (Completed) before the client was judged (stage WaitingForDeploy)");
			Reporter.Instance.UpdateReferences(null!, _ => { }, null!);
			typeof(UE.LaunchOn).GetMethod("OnRoleResultsSettled", BindingFlags.NonPublic | BindingFlags.Instance)!.Invoke(Node, null);
			return Node.GetTestResult();
		}

		[TestMethod]
		public void OnRoleResultsSettled_UnjudgedClientAfterAPass_SetsFailed()
		{
			Assert.AreEqual(TestResult.Failed, SettleWithUnjudgedClient(TestResult.Passed));
		}

		[TestMethod]
		public void OnRoleResultsSettled_UnjudgedClientAfterAnInterrupt_KeepsTheInterrupt()
		{
			Assert.AreEqual(TestResult.OperationalException, SettleWithUnjudgedClient(TestResult.OperationalException));
			Assert.AreEqual(TestResult.TimedOut, SettleWithUnjudgedClient(TestResult.TimedOut));
		}

		[TestMethod]
		public void Config_InstallOnlyRole_StaysOutOfTheSession()
		{
			UnrealSessionRole InstallOnlyClient = Client(bDeferred: false);
			InstallOnlyClient.InstallOnly = true;
			StringAssert.Contains(Apply(new LaunchOnConfig(), Editor(), InstallOnlyClient), LocalRun);
		}
	}
}
