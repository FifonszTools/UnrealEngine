// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool;

namespace Gauntlet.Tests.LaunchOn
{
	/// <summary>
	/// LaunchOnBuildGuard: the client ran the build Launch On deployed only when the package was updated, the client reached the editor's
	/// Zen server through the staged settings, and it echoed this run's id. Each rule fails on its own.
	/// </summary>
	[TestClass]
	public sealed class LaunchOnBuildGuardTests
	{
		private const string RunId = "0f8fad5b-d9cb-469f-a165-70867728950e";

		private static LaunchOnBuildEvidence Good()
		{
			return new LaunchOnBuildEvidence
			{
				LastUpdateBefore = "2026-12-10 09:00:01",
				LastUpdateAfter = "2026-12-10 10:14:52",
				LastUpdateAfterLaunch = "2026-12-10 10:14:52",
				RunId = RunId,
				ClientLog = string.Join("\n",
					"LogInit: Command Line: ../../../MyProject/MyProject.uproject /Game/Maps/Entry -iterative -LaunchOnRunId=" + RunId,
					"LogZenStore: Using settings from ue.projectstore",
					"LogZenStore: Zen store connection established to 127.0.0.1:8558"),
			};
		}

		private static void AssertOneFailure(LaunchOnBuildEvidence Evidence, string Expected)
		{
			IReadOnlyList<string> Reasons = LaunchOnBuildGuard.Evaluate(Evidence);
			Assert.AreEqual(1, Reasons.Count, string.Join(" | ", Reasons));
			StringAssert.Contains(Reasons[0], Expected);
		}

		[TestMethod]
		public void Evaluate_AllRulesHold_NoReasons()
		{
			Assert.AreEqual(0, LaunchOnBuildGuard.Evaluate(Good()).Count);
		}

		[TestMethod]
		public void Evaluate_PackageNotUpdated_Fails()
		{
			LaunchOnBuildEvidence Evidence = Good();
			Evidence.LastUpdateAfter = Evidence.LastUpdateBefore;
			Evidence.LastUpdateAfterLaunch = Evidence.LastUpdateBefore;
			AssertOneFailure(Evidence, "not updated");
		}

		[TestMethod]
		public void Evaluate_UpdateTimeUnread_Fails()
		{
			LaunchOnBuildEvidence Evidence = Good();
			Evidence.LastUpdateBefore = "";
			AssertOneFailure(Evidence, "could not be read");
		}

		[TestMethod]
		public void Evaluate_ClientLaunchReinstalledThePackage_Fails()
		{
			// The launch installed its own build over Launch On's: the client ran the session's build, even with Launch On's update seen
			LaunchOnBuildEvidence Evidence = Good();
			Evidence.LastUpdateAfterLaunch = "2026-12-10 10:20:07";
			AssertOneFailure(Evidence, "updated again by the client launch");
		}

		[TestMethod]
		public void Evaluate_UpdateTimeAfterLaunchUnread_Fails()
		{
			LaunchOnBuildEvidence Evidence = Good();
			Evidence.LastUpdateAfterLaunch = "";
			AssertOneFailure(Evidence, "could not be read after the client launch");
		}

		[TestMethod]
		public void Evaluate_NoZenConnection_Fails()
		{
			LaunchOnBuildEvidence Evidence = Good();
			Evidence.ClientLog = Evidence.ClientLog.Replace(LaunchOnBuildGuard.ZenConnectedLine, "Zen store connection failed");
			AssertOneFailure(Evidence, LaunchOnBuildGuard.ZenConnectedLine);
		}

		[TestMethod]
		public void Evaluate_NoProjectStoreSettings_Fails()
		{
			LaunchOnBuildEvidence Evidence = Good();
			Evidence.ClientLog = Evidence.ClientLog.Replace(LaunchOnBuildGuard.ProjectStoreLine, "Using default host");
			AssertOneFailure(Evidence, LaunchOnBuildGuard.ProjectStoreLine);
		}

		[TestMethod]
		public void Evaluate_RunIdNotEchoed_Fails()
		{
			LaunchOnBuildEvidence Evidence = Good();
			Evidence.ClientLog = Evidence.ClientLog.Replace("-LaunchOnRunId=" + RunId, "");
			AssertOneFailure(Evidence, RunId);
		}

		[TestMethod]
		public void Evaluate_OnlyALongerRunIdEchoed_Fails()
		{
			// Another run's id that starts with this one is not this run
			LaunchOnBuildEvidence Evidence = Good();
			Evidence.ClientLog = Evidence.ClientLog.Replace("-LaunchOnRunId=" + RunId, "-LaunchOnRunId=" + RunId + "-2");
			AssertOneFailure(Evidence, RunId);
		}

		[TestMethod]
		public void Evaluate_NoRunId_Fails()
		{
			LaunchOnBuildEvidence Evidence = Good();
			Evidence.RunId = "";
			AssertOneFailure(Evidence, "run id");
		}

		[TestMethod]
		public void Evaluate_EmptyLog_FailsEveryLogRule()
		{
			LaunchOnBuildEvidence Evidence = Good();
			Evidence.ClientLog = "";
			Assert.AreEqual(3, LaunchOnBuildGuard.Evaluate(Evidence).Count);
		}

		[TestMethod]
		public void Evaluate_NullEvidence_Throws()
		{
			Assert.ThrowsExactly<ArgumentNullException>(() => LaunchOnBuildGuard.Evaluate(null!));
		}

		private sealed class FakeUpdateTime : ILaunchOnPackageUpdateTime
		{
			private readonly UnrealTargetPlatform Platform;

			public FakeUpdateTime(UnrealTargetPlatform InPlatform)
			{
				Platform = InPlatform;
			}

			public bool CanSupportPlatform(UnrealTargetPlatform InPlatform) => InPlatform == Platform;

			public string ReadPackageUpdateTime(IAppInstall ClientInstall) => "2026-12-10 10:00:00";
		}

		private sealed class OtherFakeUpdateTime : ILaunchOnPackageUpdateTime
		{
			public bool CanSupportPlatform(UnrealTargetPlatform InPlatform) => InPlatform == UnrealTargetPlatform.Android;

			public string ReadPackageUpdateTime(IAppInstall ClientInstall) => "";
		}

		[TestMethod]
		public void NoUpdateTime_FailsClosed()
		{
			// A platform with no reader of its own can't pass the guard by reading nothing: the read raises, so the test interrupts
			// before Launch On instead of failing after it
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => NoLaunchOnPackageUpdateTime.Instance.ReadPackageUpdateTime(null!));
			StringAssert.Contains(Ex.Message, "update time");
		}

		[TestMethod]
		public void SelectUpdateTime_NoSupportingCandidate_ReturnsTheFailClosedDefault()
		{
			Assert.AreSame(NoLaunchOnPackageUpdateTime.Instance, LaunchOnPackageUpdateTimes.Select(Array.Empty<ILaunchOnPackageUpdateTime>(), UnrealTargetPlatform.Android));
			Assert.AreSame(NoLaunchOnPackageUpdateTime.Instance, LaunchOnPackageUpdateTimes.Select(null!, UnrealTargetPlatform.Android));
			ILaunchOnPackageUpdateTime[] Candidates = { new FakeUpdateTime(UnrealTargetPlatform.Win64) };
			Assert.AreSame(NoLaunchOnPackageUpdateTime.Instance, LaunchOnPackageUpdateTimes.Select(Candidates, UnrealTargetPlatform.Android));
		}

		[TestMethod]
		public void SelectUpdateTime_OneSupportingCandidate_ReturnsIt()
		{
			FakeUpdateTime Android = new FakeUpdateTime(UnrealTargetPlatform.Android);
			ILaunchOnPackageUpdateTime[] Candidates = { new FakeUpdateTime(UnrealTargetPlatform.Win64), Android };
			Assert.AreSame(Android, LaunchOnPackageUpdateTimes.Select(Candidates, UnrealTargetPlatform.Android));
		}

		[TestMethod]
		public void SelectUpdateTime_TwoSupportingCandidates_ThrowsNamingBoth()
		{
			ILaunchOnPackageUpdateTime[] Candidates = { new FakeUpdateTime(UnrealTargetPlatform.Android), new OtherFakeUpdateTime() };
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnPackageUpdateTimes.Select(Candidates, UnrealTargetPlatform.Android));
			StringAssert.Contains(Ex.Message, nameof(FakeUpdateTime));
			StringAssert.Contains(Ex.Message, nameof(OtherFakeUpdateTime));
		}

		[TestMethod]
		public void FindAllUpdateTimes_LeavesOutTheDefault()
		{
			Assert.IsFalse(LaunchOnPackageUpdateTimes.FindAll().Any(Reader => Reader is NoLaunchOnPackageUpdateTime));
		}
	}
}
