// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Reflection;
using System.Runtime.CompilerServices;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool;

namespace Gauntlet.Tests.Platform.Android
{
	/// <summary>
	/// The Android Launch On parts: the package update time read from canned dumpsys output, the reserved device's id, and their
	/// selection by platform (no build, no device)
	/// </summary>
	[TestClass]
	public sealed class AndroidLaunchOnTests
	{
		private const string Package = "com.epicgames.Game";
		private const string FakeSerial = "FAKE-SERIAL-01";

		/// <summary>The part of adb shell dumpsys package that matters, as a recent Android prints it</summary>
		private const string DumpsysOutput =
			"Activity Resolver Table:\n" +
			"  Non-Data Actions:\n" +
			"      android.intent.action.MAIN:\n" +
			"        1a2b3c4 com.epicgames.Game/com.epicgames.unreal.SplashActivity filter 5d6e7f8\n" +
			"\n" +
			"Packages:\n" +
			"  Package [com.epicgames.Game] (9a8b7c6):\n" +
			"    userId=10234\n" +
			"    pkg=Package{1f2e3d4 com.epicgames.Game}\n" +
			"    versionCode=1 minSdk=26 targetSdk=34\n" +
			"    versionName=1.0\n" +
			"    timeStamp=2026-12-10 09:58:41\n" +
			"    firstInstallTime=2026-12-09 17:02:13\n" +
			"    lastUpdateTime=2026-12-10 09:58:44\n" +
			"    installerPackageName=null\n" +
			"    User 0: ceDataInode=123456 installed=true hidden=false suspended=false\n";

		private static string Dumpsys(string LastUpdateLine) => DumpsysOutput.Replace("    lastUpdateTime=2026-12-10 09:58:44\n", LastUpdateLine);

		[TestMethod]
		public void ParseUpdateTime_ReturnsTheLastUpdateTime()
		{
			Assert.AreEqual("2026-12-10 09:58:44", AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, DumpsysOutput));
		}

		[TestMethod]
		public void ParseUpdateTime_CrlfOutput_ReturnsTheLastUpdateTime()
		{
			// adb on Windows hosts can hand the output back with CRLF line ends
			Assert.AreEqual("2026-12-10 09:58:44", AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, DumpsysOutput.Replace("\n", "\r\n")));
		}

		[TestMethod]
		public void ParseUpdateTime_OnlyTheGreppedLine_ReturnsTheLastUpdateTime()
		{
			// What TargetDeviceAndroid's dumpsys | grep lastUpdateTime prints
			Assert.AreEqual("2026-12-10 09:58:44", AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, "    lastUpdateTime=2026-12-10 09:58:44\n"));
		}

		[TestMethod]
		public void ParseUpdateTime_SameTimeTwice_ReturnsIt()
		{
			string Output = DumpsysOutput + "Hidden system packages:\n  Package [com.epicgames.Game] (1b2c3d4):\n    lastUpdateTime=2026-12-10 09:58:44\n";
			Assert.AreEqual("2026-12-10 09:58:44", AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, Output));
		}

		[TestMethod]
		public void ParseUpdateTime_TwoDifferentTimes_FailsClosed()
		{
			// Which one is the installed package's can't be told, so the guard must not judge on either
			string Output = DumpsysOutput + "Hidden system packages:\n  Package [com.epicgames.Game] (1b2c3d4):\n    lastUpdateTime=2026-12-01 08:00:00\n";
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, Output));
			StringAssert.Contains(Ex.Message, Package);
		}

		[TestMethod]
		public void ParseUpdateTime_PackageNotInstalled_FailsClosed()
		{
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, "Unable to find package: com.epicgames.Game\n"));
			StringAssert.Contains(Ex.Message, Package);
		}

		[TestMethod]
		public void ParseUpdateTime_NoLastUpdateLine_FailsClosed()
		{
			Assert.ThrowsExactly<LaunchOnException>(() => AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, Dumpsys("")));
		}

		[TestMethod]
		public void ParseUpdateTime_EmptyOrNullOutput_FailsClosed()
		{
			Assert.ThrowsExactly<LaunchOnException>(() => AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, ""));
			Assert.ThrowsExactly<LaunchOnException>(() => AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, null));
		}

		[TestMethod]
		[DataRow("    lastUpdateTime=\n")]
		[DataRow("    lastUpdateTime=null\n")]
		[DataRow("    lastUpdateTime=2026-12-10\n")]
		[DataRow("    lastUpdateTime=2026-12-10 09:58\n")]
		[DataRow("    lastUpdateTime=2026-12-10 09:58:44 extra\n")]
		[DataRow("    lastUpdateTime=10/12/2026 09:58:44\n")]
		[DataRow("    lastUpdateTime=2026-1Z-10 09:58:44\n")]
		public void ParseUpdateTime_GarbledTime_FailsClosed(string LastUpdateLine)
		{
			Assert.ThrowsExactly<LaunchOnException>(() => AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, Dumpsys(LastUpdateLine)));
		}

		[TestMethod]
		public void ParseUpdateTime_AdbFailed_FailsClosedWithoutTheOutput()
		{
			// A failed adb call shows nothing about the package, even with a time in its output. The output is device output: it is left
			// out of the message
			string Output = DumpsysOutput + "error: device '" + FakeSerial + "' not found\n";
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 1, Output));
			StringAssert.Contains(Ex.Message, "exit code 1");
			Assert.IsFalse(Ex.Message.Contains(FakeSerial, StringComparison.Ordinal), Ex.Message);
		}

		[TestMethod]
		public void ParseUpdateTime_GarbledOutput_LeavesTheOutputOutOfTheMessage()
		{
			string Output = "error: device '" + FakeSerial + "' offline\n";
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => AndroidLaunchOnPackageUpdateTime.ParseLastUpdateTime(Package, 0, Output));
			Assert.IsFalse(Ex.Message.Contains(FakeSerial, StringComparison.Ordinal), Ex.Message);
		}

		[TestMethod]
		[DataRow("")]
		[DataRow("com.epicgames.Game; reboot")]
		[DataRow("com.epicgames.Game | grep x")]
		[DataRow("com.epicgames.Game $(id)")]
		public void IsPackageName_RejectsWhatIsNotAPackageName(string Name)
		{
			// The name goes into a device shell command, so only a plain package name may
			Assert.IsFalse(AndroidLaunchOnPackageUpdateTime.IsPackageName(Name));
		}

		[TestMethod]
		[DataRow("com.epicgames.Game")]
		[DataRow("com.YourCompany.My_Project2")]
		public void IsPackageName_AcceptsPackageNames(string Name)
		{
			Assert.IsTrue(AndroidLaunchOnPackageUpdateTime.IsPackageName(Name));
		}

		[TestMethod]
		public void ReadUpdateTime_NoInstall_FailsClosed()
		{
			Assert.ThrowsExactly<LaunchOnException>(() => new AndroidLaunchOnPackageUpdateTime().ReadPackageUpdateTime(null!));
		}

		[TestMethod]
		public void ReadUpdateTime_NotAnAndroidInstall_FailsClosed()
		{
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => new AndroidLaunchOnPackageUpdateTime().ReadPackageUpdateTime(new FakeInstall()));
			StringAssert.Contains(Ex.Message, "not an Android install");
		}

		[TestMethod]
		public void ReadDeviceId_AndroidDevice_ReturnsItsSerial()
		{
			// Built without its constructor, which talks to adb; the finalizer would too
			TargetDeviceAndroid Device = (TargetDeviceAndroid)RuntimeHelpers.GetUninitializedObject(typeof(TargetDeviceAndroid));
			GC.SuppressFinalize(Device);
			typeof(TargetDeviceAndroid).GetProperty(nameof(TargetDeviceAndroid.DeviceName))!.SetValue(Device, FakeSerial);
			Assert.AreEqual(FakeSerial, new AndroidLaunchOnDeviceId().ReadDeviceId(Device));
		}

		[TestMethod]
		public void DeviceIdFromSerial_ReturnsTheSerialVerbatim()
		{
			// An address serial keeps its colon: the editor knows the device by the adb serial, not the sanitized name
			Assert.AreEqual(FakeSerial, AndroidLaunchOnDeviceId.FromSerial(FakeSerial));
			Assert.AreEqual("192.0.2.1:5555", AndroidLaunchOnDeviceId.FromSerial("192.0.2.1:5555"));
		}

		[TestMethod]
		[DataRow(null)]
		[DataRow("")]
		[DataRow("   ")]
		public void DeviceIdFromSerial_NoSerial_FailsClosed(string? Serial)
		{
			Assert.ThrowsExactly<LaunchOnException>(() => AndroidLaunchOnDeviceId.FromSerial(Serial));
		}

		[TestMethod]
		public void ReadDeviceId_NoDevice_FailsClosed()
		{
			Assert.ThrowsExactly<LaunchOnException>(() => new AndroidLaunchOnDeviceId().ReadDeviceId(null!));
		}

		[TestMethod]
		public void ReadDeviceId_NotAnAndroidDevice_FailsClosed()
		{
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => new AndroidLaunchOnDeviceId().ReadDeviceId(new FakeInstall().Device));
			StringAssert.Contains(Ex.Message, "not an Android device");
		}

		[TestMethod]
		public void SupportsAndroidOnly()
		{
			Assert.IsTrue(new AndroidLaunchOnPackageUpdateTime().CanSupportPlatform(UnrealTargetPlatform.Android));
			Assert.IsTrue(new AndroidLaunchOnDeviceId().CanSupportPlatform(UnrealTargetPlatform.Android));
			foreach (UnrealTargetPlatform Other in new[] { UnrealTargetPlatform.Win64, UnrealTargetPlatform.IOS, UnrealTargetPlatform.TVOS, UnrealTargetPlatform.Linux, UnrealTargetPlatform.Mac })
			{
				Assert.IsFalse(new AndroidLaunchOnPackageUpdateTime().CanSupportPlatform(Other), Other.ToString());
				Assert.IsFalse(new AndroidLaunchOnDeviceId().CanSupportPlatform(Other), Other.ToString());
			}
		}

		[TestMethod]
		public void Discovery_SelectsTheAndroidUpdateTimeReaderForAndroidOnly()
		{
			// The node finds readers by reflection; Android gets this one, other platforms still get the fail-closed default
			IReadOnlyList<ILaunchOnPackageUpdateTime> Readers = LaunchOnPackageUpdateTimes.FindAll();
			Assert.IsInstanceOfType<AndroidLaunchOnPackageUpdateTime>(LaunchOnPackageUpdateTimes.Select(Readers, UnrealTargetPlatform.Android));
			Assert.AreSame(NoLaunchOnPackageUpdateTime.Instance, LaunchOnPackageUpdateTimes.Select(Readers, UnrealTargetPlatform.Win64));
		}

		[TestMethod]
		public void Discovery_SelectsTheAndroidDeviceIdSourceForAndroidOnly()
		{
			IReadOnlyList<ILaunchOnDeviceIdSource> Sources = LaunchOnDeviceIdSources.FindAll();
			Assert.IsInstanceOfType<AndroidLaunchOnDeviceId>(LaunchOnDeviceIdSources.Select(Sources, UnrealTargetPlatform.Android));
			Assert.AreSame(NoLaunchOnDeviceId.Instance, LaunchOnDeviceIdSources.Select(Sources, UnrealTargetPlatform.Win64));
		}

		[TestMethod]
		public void Discovery_SelectsTheAndroidCommandLineSourceForAndroidOnly()
		{
			IReadOnlyList<ILaunchOnCommandLineSource> Sources = LaunchOnCommandLineSources.FindAll();
			Assert.IsInstanceOfType<AndroidLaunchOnCommandLineSource>(LaunchOnCommandLineSources.Select(Sources, UnrealTargetPlatform.Android));
			Assert.AreSame(NoLaunchOnCommandLine.Instance, LaunchOnCommandLineSources.Select(Sources, UnrealTargetPlatform.Win64));
		}

		[TestMethod]
		public void CommandLineSource_ReadsAndroidStageDirectoriesOnly()
		{
			Assert.IsTrue(AndroidLaunchOnCommandLineSource.IsStageDirectory("Android"));
			Assert.IsTrue(AndroidLaunchOnCommandLineSource.IsStageDirectory("android_ASTC"));
			Assert.IsFalse(AndroidLaunchOnCommandLineSource.IsStageDirectory("AndroidClient"));
			Assert.IsFalse(AndroidLaunchOnCommandLineSource.IsStageDirectory("Windows"));
			Assert.IsFalse(AndroidLaunchOnCommandLineSource.IsStageDirectory(null!));
		}

		[TestMethod]
		public void CommandLineSource_ReadsThisRunsFileUnderTheProjectsStagedBuilds()
		{
			string Project = Path.Combine(Path.GetTempPath(), "AndroidLaunchOnTests", Guid.NewGuid().ToString("N"));
			try
			{
				string StageDir = Path.Combine(Project, "Saved", "StagedBuilds", "Android");
				Directory.CreateDirectory(StageDir);
				DateTime RunStart = DateTime.UtcNow.AddMinutes(-1);
				File.WriteAllText(Path.Combine(StageDir, "UECommandLine.txt"), "../../../P/P.uproject -iterative");
				Assert.AreEqual("../../../P/P.uproject -iterative", new AndroidLaunchOnCommandLineSource().ReadStagedCommandLine(Project, RunStart));
				LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => new AndroidLaunchOnCommandLineSource().ReadStagedCommandLine(Project, DateTime.UtcNow.AddMinutes(1)));
				StringAssert.Contains(Ex.Message, "older than the run");
			}
			finally
			{
				if (Directory.Exists(Project))
				{
					Directory.Delete(Project, true);
				}
			}
		}

		[TestMethod]
		public void Discovery_SelectsTheAndroidHostConnectionForAndroidOnly()
		{
			IReadOnlyList<ILaunchOnHostConnection> Connections = LaunchOnHostConnections.FindAll();
			Assert.IsInstanceOfType<AndroidLaunchOnHostConnection>(LaunchOnHostConnections.Select(Connections, UnrealTargetPlatform.Android));
			Assert.AreSame(NoLaunchOnHostConnection.Instance, LaunchOnHostConnections.Select(Connections, UnrealTargetPlatform.Win64));
		}

		[TestMethod]
		public void HostConnection_ForwardsAndRemovesTheZenPort()
		{
			// The port the editor writes to ue.projectstore; the client dials [::1] on the device
			Assert.AreEqual(8558, AndroidLaunchOnHostConnection.ZenPort);
			Assert.AreEqual("reverse tcp:8558 tcp:8558", AndroidLaunchOnHostConnection.ReverseArguments(AndroidLaunchOnHostConnection.ZenPort));
			Assert.AreEqual("reverse --remove tcp:8558", AndroidLaunchOnHostConnection.RemoveReverseArguments(AndroidLaunchOnHostConnection.ZenPort));
		}

		[TestMethod]
		public void HostConnection_NotAnAndroidInstall_RaisesOnOpenAndIgnoresClose()
		{
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => new AndroidLaunchOnHostConnection().Open(new FakeInstall()));
			StringAssert.Contains(Ex.Message, "not an Android install");
			new AndroidLaunchOnHostConnection().Close(new FakeInstall());
			new AndroidLaunchOnHostConnection().Close(null);
		}

		private sealed class FakeInstall : IAppInstall
		{
			public string Name => "Fake";

			public ITargetDevice Device { get; } = DispatchProxy.Create<ITargetDevice, FakeDevice>();

			public IAppInstance Run() => throw new NotSupportedException();
		}

		/// <summary>A device that is not an Android one; any call on it fails, as none is expected</summary>
		public class FakeDevice : DispatchProxy
		{
			protected override object? Invoke(MethodInfo? TargetMethod, object?[]? Args) => throw new NotSupportedException(TargetMethod?.Name);
		}
	}
}
