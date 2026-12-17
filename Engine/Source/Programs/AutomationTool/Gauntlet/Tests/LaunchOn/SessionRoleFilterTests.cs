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
	/// AutomationTestConfig.IsPartOfThisSession: which roles take part in the automation session. The default leaves out InstallOnly roles
	/// only; every other role keeps today's arguments. No build, no device: ApplyToConfig on plain roles.
	/// </summary>
	[TestClass]
	[DoNotParallelize]
	public sealed class SessionRoleFilterTests
	{
		private const string TestName = "Editor.LaunchOn";
		private const string LocalRun = "RunTest " + TestName + ";Quit;";
		private const string RemoteSession = "StartRemoteSession";

		// UAT sets it at startup and the base arguments read it; a test host never starts UAT
		private static readonly FieldInfo IsBuildMachineField = typeof(AutomationTool.Automation).GetField("bIsBuildMachine", BindingFlags.NonPublic | BindingFlags.Static)!;

		BuildTestEnvironment Environment = null!;
		object? SavedIsBuildMachine;

		[TestInitialize]
		public void Setup()
		{
			Environment = new BuildTestEnvironment();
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

		/// <summary>A config that also leaves out deferred roles, as a test that launches its client itself does</summary>
		private sealed class DeferredClientConfig : AutomationTestConfig
		{
			protected override bool IsPartOfThisSession(UnrealSessionRole Role)
			{
				return base.IsPartOfThisSession(Role) && !Role.DeferredLaunch;
			}
		}

		private static UnrealSessionRole Editor()
		{
			return new UnrealSessionRole(UnrealTargetRole.Editor, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development);
		}

		private static UnrealSessionRole Client(bool bInstallOnly = false, bool bDeferred = false)
		{
			return new UnrealSessionRole(UnrealTargetRole.Client, UnrealTargetPlatform.Android, UnrealTargetConfiguration.Development)
			{
				InstallOnly = bInstallOnly,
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

		private static void AssertNoAutomationWorkerArguments(string CommandLine)
		{
			foreach (string Argument in new[] { "-messaging", "-sessionid", "TcpMessagingConnect", "Automation List" })
			{
				Assert.IsFalse(CommandLine.Contains(Argument, StringComparison.OrdinalIgnoreCase), $"Unexpected {Argument} in: {CommandLine}");
			}
		}

		[TestMethod]
		public void Default_EditorWithInstallOnlyClient_RunsTestsLocally()
		{
			string CommandLine = Apply(new AutomationTestConfig(), Editor(), Client(bInstallOnly: true));
			StringAssert.Contains(CommandLine, LocalRun);
			Assert.IsFalse(CommandLine.Contains(RemoteSession), "Unexpected remote session in: " + CommandLine);
		}

		[TestMethod]
		public void Default_InstallOnlyClient_GetsNoAutomationWorkerArguments()
		{
			UnrealSessionRole InstallOnlyClient = Client(bInstallOnly: true);
			AssertNoAutomationWorkerArguments(Apply(new AutomationTestConfig(), InstallOnlyClient, Editor()));
		}

		[TestMethod]
		public void Default_EditorAlone_RunsTestsLocally()
		{
			// Unchanged: the editor-only case of every EditorAutomation run
			string CommandLine = Apply(new AutomationTestConfig(), Editor());
			StringAssert.Contains(CommandLine, LocalRun);
			Assert.IsFalse(CommandLine.Contains(RemoteSession), "Unexpected remote session in: " + CommandLine);
		}

		[TestMethod]
		public void Default_EditorWithClient_StartsRemoteSession()
		{
			// Unchanged: TargetAutomation's editor still hosts a remote session for its client
			StringAssert.Contains(Apply(new AutomationTestConfig(), Editor(), Client()), RemoteSession);
		}

		[TestMethod]
		public void Default_Client_GetsAutomationWorkerArguments()
		{
			// Unchanged: TargetAutomation's client still joins the editor's session
			AutomationTestConfig Config = new AutomationTestConfig();
			string CommandLine = Apply(Config, Client(), Editor());
			StringAssert.Contains(CommandLine, "-messaging");
			StringAssert.Contains(CommandLine, Config.SessionID);
		}

		[TestMethod]
		public void Default_EditorWithDeferredClient_StartsRemoteSession()
		{
			// The default is not "every deferred role": cook-on-the-fly defers its clients and they still join the session
			StringAssert.Contains(Apply(new AutomationTestConfig(), Editor(), Client(bDeferred: true)), RemoteSession);
		}

		[TestMethod]
		public void Override_EditorWithExcludedDeferredClient_RunsTestsLocally()
		{
			string CommandLine = Apply(new DeferredClientConfig(), Editor(), Client(bDeferred: true));
			StringAssert.Contains(CommandLine, LocalRun);
			Assert.IsFalse(CommandLine.Contains(RemoteSession), "Unexpected remote session in: " + CommandLine);
		}

		[TestMethod]
		public void Override_ExcludedDeferredClient_GetsNoAutomationWorkerArguments()
		{
			AssertNoAutomationWorkerArguments(Apply(new DeferredClientConfig(), Client(bDeferred: true), Editor()));
		}

		[TestMethod]
		public void Override_ExcludedRole_StillGetsBaseArguments()
		{
			// Only the automation arguments are left out; the base test arguments still apply
			StringAssert.Contains(Apply(new DeferredClientConfig(), Client(bDeferred: true), Editor()), "-stdout");
		}
	}
}
