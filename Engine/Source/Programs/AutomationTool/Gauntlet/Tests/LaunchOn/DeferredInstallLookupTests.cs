// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using Gauntlet.SelfTest;
using Gauntlet.Tests.BuildSource;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool;

namespace Gauntlet.Tests.LaunchOn
{
	/// <summary>
	/// UnrealSessionInstance.FindInstallForDeferredRole (public; the node reaches it through TestInstance), which a Launch On test uses to reach the install of its deferred client: the session
	/// installs the deferred role on its reserved device at start and runs nothing until the role is launched
	/// </summary>
	[TestClass]
	[DoNotParallelize]
	public sealed class DeferredInstallLookupTests
	{
		BuildTestEnvironment Environment = null!;
		FakeTargetDevice ClientDevice = null!;
		UnrealSession Session = null!;
		UnrealSessionRole ClientRole = null!;

		[TestInitialize]
		public void Setup()
		{
			Environment = new BuildTestEnvironment();
			ClientDevice = new FakeTargetDevice("FakeClient", UnrealTargetPlatform.Win64);
			DevicePool.Instance.RegisterDevice(ClientDevice, new UnrealDeviceTargetConstraint(UnrealTargetPlatform.Win64));

			UnrealBuildSource Source = FakeBuildSource.Create(BuildTestEnvironment.ProjectName, BuildTestEnvironment.ProjectFile,
				BuildTestEnvironment.UnrealPath,
				new FakeBuild(UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development, UnrealTargetRole.Client));

			ClientRole = new UnrealSessionRole(UnrealTargetRole.Client, UnrealTargetPlatform.Win64, UnrealTargetConfiguration.Development)
			{
				Constraint = new UnrealDeviceTargetConstraint(UnrealTargetPlatform.Win64),
				DeferredLaunch = true,
			};
			Session = new UnrealSession(Source, new[] { ClientRole });
		}

		[TestCleanup]
		public void Cleanup()
		{
			Session.ShutdownSession(true);
			DevicePool.Shutdown();
			Environment.Dispose();
		}

		[TestMethod]
		public void FindInstallForDeferredRole_AfterLaunchSession_IsTheReservedDevicesInstall()
		{
			UnrealSessionInstance? Instance = Session.LaunchSession();
			Assert.IsNotNull(Instance);

			IAppInstall Install = Instance.FindInstallForDeferredRole(ClientRole);

			Assert.IsNotNull(Install);
			Assert.AreSame(ClientDevice, Install.Device);
			Assert.AreSame(ClientDevice, Session.RolesToDevices[ClientRole]);
			Assert.AreEqual(1, ClientDevice.InstalledBuilds.Count);
			Assert.AreEqual(0, ClientDevice.Launched.Count, "The deferred role ran before it was launched");
		}
	}
}
