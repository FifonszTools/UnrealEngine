// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using Gauntlet.SelfTest;
using Gauntlet.Tests.BuildSource;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool;

namespace Gauntlet.Tests.LaunchOn
{
	/// <summary>
	/// LaunchOnSession.TryFindDeferredClient on fake devices: it finds the deferred client's install, and it looks among the deferred roles
	/// before asking the session for an install, so a session without one is a plain false with a reason. Also the setup checks the node
	/// runs before the session starts.
	/// </summary>
	[TestClass]
	[DoNotParallelize]
	public sealed class LaunchOnDeferredClientTests
	{
		BuildTestEnvironment Environment = null!;
		FakeTargetDevice ClientDevice = null!;
		UnrealSession? Session;

		[TestInitialize]
		public void Setup()
		{
			Environment = new BuildTestEnvironment();
			ClientDevice = new FakeTargetDevice("FakeClient", UnrealTargetPlatform.Win64);
			DevicePool.Instance.RegisterDevice(ClientDevice, new UnrealDeviceTargetConstraint(UnrealTargetPlatform.Win64));
		}

		[TestCleanup]
		public void Cleanup()
		{
			Session?.ShutdownSession(true);
			DevicePool.Shutdown();
			Environment.Dispose();
		}

		private UnrealSessionInstance LaunchWithClient(bool bDeferred, out UnrealSessionRole ClientRole)
		{
			UnrealBuildSource Source = FakeBuildSource.Create(BuildTestEnvironment.ProjectName, BuildTestEnvironment.ProjectFile,
				BuildTestEnvironment.UnrealPath,
				new FakeBuild(UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development, UnrealTargetRole.Client));

			ClientRole = new UnrealSessionRole(UnrealTargetRole.Client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development)
			{
				Constraint = new UnrealDeviceTargetConstraint(UnrealTargetPlatform.Win64),
				DeferredLaunch = bDeferred,
			};
			Session = new UnrealSession(Source, new[] { ClientRole });
			UnrealSessionInstance? Instance = Session.LaunchSession();
			Assert.IsNotNull(Instance);
			return Instance;
		}

		[TestMethod]
		public void TryFindDeferredClient_DeferredClient_IsTheReservedDevicesInstall()
		{
			UnrealSessionInstance Instance = LaunchWithClient(bDeferred: true, out UnrealSessionRole ClientRole);

			bool bFound = LaunchOnSession.TryFindDeferredClient(Instance, out UnrealSessionRole? FoundRole, out IAppInstall? Install, out string Reason);

			Assert.IsTrue(bFound, Reason);
			Assert.AreSame(ClientRole, FoundRole);
			Assert.IsNotNull(Install);
			Assert.AreSame(ClientDevice, Install.Device);
			Assert.AreEqual(0, ClientDevice.Launched.Count, "Looking up the install must not launch the client");
		}

		[TestMethod]
		public void TryFindDeferredClient_ClientLaunchedWithTheSession_IsFalseWithAReason()
		{
			UnrealSessionInstance Instance = LaunchWithClient(bDeferred: false, out _);
			Assert.IsFalse(Instance.DeferredRoles.Any(), "Precondition: no deferred role");

			bool bFound = LaunchOnSession.TryFindDeferredClient(Instance, out UnrealSessionRole? FoundRole, out IAppInstall? Install, out string Reason);

			Assert.IsFalse(bFound);
			Assert.IsNull(FoundRole);
			Assert.IsNull(Install);
			StringAssert.Contains(Reason, "no deferred client");
		}

		[TestMethod]
		public void TryFindDeferredClient_NoSessionInstance_IsFalseWithAReason()
		{
			bool bFound = LaunchOnSession.TryFindDeferredClient(null, out _, out _, out string Reason);
			Assert.IsFalse(bFound);
			Assert.IsFalse(string.IsNullOrWhiteSpace(Reason));
		}

		[TestMethod]
		public void GetInstallConfig_IsTheInstallsConfigNotTheRoles()
		{
			// The device launches with the install's command line: the role's own arguments plus what the session and the test added
			UnrealSessionInstance Instance = LaunchWithClient(bDeferred: true, out UnrealSessionRole ClientRole);
			ClientRole.CommandLine = "-RoleOnly";

			string CommandLine = LaunchOnSession.GetInstallConfig(Session!, ClientRole).CommandLine ?? "";

			StringAssert.Contains(CommandLine, "-DeviceTag=" + ClientDevice.Name);
			Assert.AreNotEqual(ClientRole.CommandLine, CommandLine);
		}

		[TestMethod]
		public void GetInstallConfig_RoleNotInstalled_Throws()
		{
			LaunchWithClient(bDeferred: true, out _);
			UnrealSessionRole Other = new UnrealSessionRole(UnrealTargetRole.Client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development);
			Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnSession.GetInstallConfig(Session!, Other));
		}

		[TestMethod]
		public void GetMissingPlatformParts_FallbackParts_NamesEachPartAndThePlatform()
		{
			// The fallbacks fail closed only after the install and the editor start, so the node interrupts before the session instead
			string Reason = LaunchOnSession.GetMissingPlatformParts(NoLaunchOnPackageUpdateTime.Instance, NoLaunchOnDeviceId.Instance, NoLaunchOnCommandLine.Instance, UnrealTargetPlatform.Win64);
			StringAssert.Contains(Reason, "Win64");
			StringAssert.Contains(Reason, "package update time reader");
			StringAssert.Contains(Reason, "device id source");
			StringAssert.Contains(Reason, "command line source");
		}

		[TestMethod]
		public void GetMissingPlatformParts_OneFallback_NamesOnlyThatPart()
		{
			string Reason = LaunchOnSession.GetMissingPlatformParts(new FakeUpdateTime(), new FakeDeviceId(), NoLaunchOnCommandLine.Instance, UnrealTargetPlatform.Android);
			StringAssert.Contains(Reason, "Android");
			StringAssert.Contains(Reason, "command line source");
			Assert.IsFalse(Reason.Contains("device id source"), Reason);
			Assert.IsFalse(Reason.Contains("package update time reader"), Reason);
		}

		[TestMethod]
		public void GetMissingPlatformParts_PlatformsOwnParts_IsEmpty()
		{
			Assert.AreEqual("", LaunchOnSession.GetMissingPlatformParts(new FakeUpdateTime(), new FakeDeviceId(), new FakeCommandLine(), UnrealTargetPlatform.Android));
		}

		private sealed class FakeUpdateTime : ILaunchOnPackageUpdateTime
		{
			public bool CanSupportPlatform(UnrealTargetPlatform Platform) => true;
			public string ReadPackageUpdateTime(IAppInstall ClientInstall) => "2026-12-10 10:00:00";
		}

		private sealed class FakeDeviceId : ILaunchOnDeviceIdSource
		{
			public bool CanSupportPlatform(UnrealTargetPlatform Platform) => true;
			public string ReadDeviceId(ITargetDevice Device) => "device";
		}

		private sealed class FakeCommandLine : ILaunchOnCommandLineSource
		{
			public bool CanSupportPlatform(UnrealTargetPlatform Platform) => true;
			public string ReadStagedCommandLine(string ProjectDirectory, DateTime NotBeforeUtc) => "Proj.uproject";
		}

		[TestMethod]
		public void GetUnsupportedSetup_CookOnTheFly_NamesIt()
		{
			// Cook on the fly adds a cook server role and its own arguments to the deferred client
			StringAssert.Contains(LaunchOnSession.GetUnsupportedSetup(true, UnrealTargetRole.Client, UnrealTargetConfiguration.Development), "cook on the fly");
		}

		[TestMethod]
		public void GetUnsupportedSetup_NonDevelopmentClient_NamesTheConfiguration()
		{
			// The editor test launches Development with no build step, so other binaries would be missing (DebugGame) or have no
			// engine log for the verdict to read (Shipping, Test)
			foreach (UnrealTargetConfiguration Configuration in new[] { UnrealTargetConfiguration.DebugGame, UnrealTargetConfiguration.Debug, UnrealTargetConfiguration.Shipping, UnrealTargetConfiguration.Test })
			{
				string Reason = LaunchOnSession.GetUnsupportedSetup(false, UnrealTargetRole.Client, Configuration);
				StringAssert.Contains(Reason, "Development client", Configuration.ToString());
				StringAssert.Contains(Reason, Configuration.ToString(), Configuration.ToString());
			}
		}

		[TestMethod]
		public void GetUnsupportedSetup_EditorGameClient_NamesTheEditorProcess()
		{
			// -build=editor (an editor test list) runs every role as an editor process on the host (UnrealTestRunner), so the client is
			// never the packaged build on the device; the test must say so before the session starts
			string Reason = LaunchOnSession.GetUnsupportedSetup(false, UnrealTargetRole.EditorGame, UnrealTargetConfiguration.Development);
			StringAssert.Contains(Reason, "editor process");
			StringAssert.Contains(Reason, "-build=editor");
		}

		[TestMethod]
		public void GetUnsupportedSetup_PackagedDevelopmentClient_IsSupported()
		{
			Assert.AreEqual("", LaunchOnSession.GetUnsupportedSetup(false, UnrealTargetRole.Client, UnrealTargetConfiguration.Development));
		}

		[TestMethod]
		public void KillOnceLaunched_LaunchEndsLater_KillsTheClient()
		{
			TaskCompletionSource<IAppInstance> Launch = new TaskCompletionSource<IAppInstance>();
			FakeAppInstance Client = new FakeAppInstance(ClientDevice, "", "", "");

			Task Kill = LaunchOnSession.KillOnceLaunched(Launch.Task);
			Assert.IsFalse(Client.WasKilled, "Nothing to kill before the launch ends");
			Launch.SetResult(Client);

			Assert.IsTrue(Kill.Wait(TimeSpan.FromSeconds(10)), "The kill did not run after the launch ended");
			Assert.IsTrue(Client.WasKilled);
		}

		[TestMethod]
		public void KillOnceLaunched_ClientAlreadyExited_IsLeftAlone()
		{
			FakeAppInstance Client = new FakeAppInstance(ClientDevice, "", "", "");
			Client.Exit(0);

			Assert.IsTrue(LaunchOnSession.KillOnceLaunched(Task.FromResult<IAppInstance>(Client)).Wait(TimeSpan.FromSeconds(10)));
			Assert.IsFalse(Client.WasKilled);
		}

		[TestMethod]
		public void KillOnceLaunched_FailedOrCancelledLaunch_EndsWithoutError()
		{
			Task Faulted = LaunchOnSession.KillOnceLaunched(Task.FromException<IAppInstance>(new LaunchOnException("launch failed")));
			Task Cancelled = LaunchOnSession.KillOnceLaunched(Task.FromCanceled<IAppInstance>(new CancellationToken(true)));
			Assert.IsTrue(Task.WaitAll(new[] { Faulted, Cancelled }, TimeSpan.FromSeconds(10)));
			Assert.AreEqual(TaskStatus.RanToCompletion, Faulted.Status);
			Assert.AreEqual(TaskStatus.RanToCompletion, Cancelled.Status);
		}
	}
}
