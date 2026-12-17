// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using Microsoft.VisualStudio.TestTools.UnitTesting;
using UE;
using UnrealBuildTool;

namespace Gauntlet.Tests.LaunchOn
{
	/// <summary>
	/// The client checks of UE.LaunchOn: the platform-neutral boot verdict (map loaded, clean exit), the package removal through the
	/// platform's package verifier, and how their results become the done-file verdict
	/// </summary>
	[TestClass]
	public sealed class LaunchOnClientChecksTests
	{
		private const string RunId = "run-1";
		private const string MapLoaded = "LogLoad: Took 1.25 seconds to LoadMap(/Game/Maps/Lvl_Start)";
		private const string OtherMapLoaded = "LogLoad: Took 0.50 seconds to LoadMap(/Game/Maps/Lvl_Other)";

		/// <summary>A run that exited cleanly on its own after loading Lvl_Start</summary>
		private static LaunchOnClientRun CleanRun(string ExpectedMap = "Lvl_Start", string ClientLog = MapLoaded)
		{
			return new LaunchOnClientRun
			{
				ClientLog = ClientLog,
				ExpectedMap = ExpectedMap,
				ExitResult = UnrealProcessResult.ExitOk,
				ExitReason = "Exit was requested: Automation SoftQuit",
				ExitCode = 0,
				bWasKilled = false,
				ProcessExitCode = null,
			};
		}

		/// <summary>Evidence on which every wrong-build rule holds</summary>
		private static LaunchOnBuildEvidence GoodEvidence()
		{
			return new LaunchOnBuildEvidence
			{
				LastUpdateBefore = "2026-12-10 10:00:00",
				LastUpdateAfter = "2026-12-10 10:30:00",
				LastUpdateAfterLaunch = "2026-12-10 10:30:00",
				ClientLog = $"{LaunchOnBuildGuard.ZenConnectedLine} host\n{LaunchOnBuildGuard.ProjectStoreLine}\n-{LaunchOnCommandLine.RunIdSwitch}={RunId}",
				RunId = RunId,
			};
		}

		[TestMethod]
		public void Boot_CleanExitAndExpectedMap_Passes()
		{
			LaunchOnCheckResult Result = LaunchOnClientBoot.Judge(CleanRun());
			Assert.IsTrue(Result.bPassed, Result.Reason);
		}

		[TestMethod]
		public void Boot_ExpectedMapByShortNameOrBareName_Passes()
		{
			Assert.IsTrue(LaunchOnClientBoot.Judge(CleanRun(ClientLog: "Took 2 seconds to LoadMap(Lvl_Start)")).bPassed);
		}

		[TestMethod]
		public void Boot_OtherMapLoaded_FailsNamingTheExpectedMap()
		{
			LaunchOnCheckResult Result = LaunchOnClientBoot.Judge(CleanRun(ClientLog: OtherMapLoaded));
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "Lvl_Start");
		}

		[TestMethod]
		public void Boot_MapNameIsMatchedWhole_NotAsAPrefix()
		{
			Assert.IsFalse(LaunchOnClientBoot.Judge(CleanRun(ClientLog: "Took 1 seconds to LoadMap(/Game/Maps/Lvl_Start_Old)")).bPassed);
		}

		[TestMethod]
		public void Boot_MapNameIsEscaped()
		{
			Assert.IsFalse(LaunchOnClientBoot.Judge(CleanRun("Lvl.Start", "Took 1 seconds to LoadMap(/Game/LvlXStart)")).bPassed,
				"A '.' in the expected map must not match any character");
		}

		[TestMethod]
		public void Boot_NoExpectedMap_AnyMapLoadPasses()
		{
			Assert.IsTrue(LaunchOnClientBoot.Judge(CleanRun("", OtherMapLoaded)).bPassed);
			Assert.IsTrue(LaunchOnClientBoot.Judge(CleanRun(null!, OtherMapLoaded)).bPassed);
		}

		[TestMethod]
		public void Boot_NoMapLoaded_Fails()
		{
			LaunchOnCheckResult Result = LaunchOnClientBoot.Judge(CleanRun("", "LogInit: Display: Engine is initialized."));
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "LoadMap");
		}

		[TestMethod]
		public void Boot_ExitNotClean_FailsWithTheExitReason()
		{
			LaunchOnClientRun Run = CleanRun();
			Run.ExitResult = UnrealProcessResult.EncounteredFatalError;
			Run.ExitReason = "Process encountered fatal error";
			Run.ExitCode = -1;
			LaunchOnCheckResult Result = LaunchOnClientBoot.Judge(Run);
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "not clean");
			StringAssert.Contains(Result.Reason, "EncounteredFatalError");
			StringAssert.Contains(Result.Reason, Run.ExitReason);
		}

		[TestMethod]
		public void Boot_KilledClient_Fails()
		{
			LaunchOnClientRun Run = CleanRun();
			Run.bWasKilled = true;
			Assert.IsFalse(LaunchOnClientBoot.Judge(Run).bPassed, "A client the test killed did not exit on its own");
		}

		[TestMethod]
		public void Boot_NonZeroProcessExitCode_Fails()
		{
			LaunchOnClientRun Run = CleanRun();
			Run.ProcessExitCode = 3;
			LaunchOnCheckResult Result = LaunchOnClientBoot.Judge(Run);
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "3");
		}

		[TestMethod]
		public void Boot_NoProcessExitCode_SaysItWasNotChecked()
		{
			LaunchOnClientRun Run = CleanRun();
			Run.ExitResult = UnrealProcessResult.TestFailure;
			StringAssert.Contains(LaunchOnClientBoot.Judge(Run).Reason, "not checked");
		}

		[TestMethod]
		public void Boot_UnknownExitResultByDefault_Fails()
		{
			// A run nobody classified can't pass
			LaunchOnClientRun Run = new LaunchOnClientRun { ClientLog = MapLoaded };
			Assert.IsFalse(LaunchOnClientBoot.Judge(Run).bPassed);
		}

		[TestMethod]
		public void Boot_MapAndExitBroken_ReportsBoth()
		{
			LaunchOnClientRun Run = CleanRun(ClientLog: OtherMapLoaded);
			Run.bWasKilled = true;
			LaunchOnCheckResult Result = LaunchOnClientBoot.Judge(Run);
			Assert.AreEqual(2, Result.Reason.Split('\n').Length, Result.Reason);
		}

		[TestMethod]
		public void Boot_NullRun_Throws()
		{
			Assert.ThrowsExactly<ArgumentNullException>(() => LaunchOnClientBoot.Judge(null!));
		}

		[TestMethod]
		public void Fail_WithoutAReason_Throws()
		{
			Assert.ThrowsExactly<ArgumentException>(() => LaunchOnCheckResult.Fail(" "));
		}

		[TestMethod]
		public void Decide_BootPassedAndGuardHolds_IsPass()
		{
			LaunchOnClientVerdict Verdict = LaunchOnClientVerdicts.Decide(LaunchOnCheckResult.Pass(), LaunchOnBuildGuard.Evaluate(GoodEvidence()), out string Reason);
			Assert.AreEqual(LaunchOnClientVerdict.Pass, Verdict);
			Assert.AreEqual("", Reason);
		}

		[TestMethod]
		public void Decide_BootFailed_IsFailWithItsReason()
		{
			LaunchOnCheckResult Boot = LaunchOnClientBoot.Judge(CleanRun(ClientLog: OtherMapLoaded));
			LaunchOnClientVerdict Verdict = LaunchOnClientVerdicts.Decide(Boot, LaunchOnBuildGuard.Evaluate(GoodEvidence()), out string Reason);
			Assert.AreEqual(LaunchOnClientVerdict.Fail, Verdict);
			StringAssert.Contains(Reason, Boot.Reason);
		}

		[TestMethod]
		public void Decide_GuardBroken_IsFailWithEveryReason()
		{
			LaunchOnBuildEvidence Evidence = GoodEvidence();
			Evidence.LastUpdateAfter = Evidence.LastUpdateBefore;
			Evidence.ClientLog = "";
			IReadOnlyList<string> GuardReasons = LaunchOnBuildGuard.Evaluate(Evidence);

			LaunchOnClientVerdict Verdict = LaunchOnClientVerdicts.Decide(LaunchOnCheckResult.Pass(), GuardReasons, out string Reason);

			Assert.AreEqual(LaunchOnClientVerdict.Fail, Verdict);
			foreach (string GuardReason in GuardReasons)
			{
				StringAssert.Contains(Reason, GuardReason);
			}
		}

		[TestMethod]
		public void Decide_NullBootResult_IsFail()
		{
			LaunchOnClientVerdict Verdict = LaunchOnClientVerdicts.Decide(null!, Array.Empty<string>(), out string Reason);
			Assert.AreEqual(LaunchOnClientVerdict.Fail, Verdict);
			Assert.IsFalse(string.IsNullOrWhiteSpace(Reason));
		}

		/// <summary>A package verifier in the test assembly: chosen only by name, like any verifier outside the engine</summary>
		private sealed class FakeVerifier : IPackageVerifier
		{
			public string Name { get; init; } = "FakeAndroid";
			public string[] AppliedArguments = Array.Empty<string>();
			public IPackageRemovalCheck? Removal;

			public bool CanSupportPlatform(UnrealTargetPlatform Platform) => Platform == UnrealTargetPlatform.Android;
			public void ApplyArguments(string[] Arguments) => AppliedArguments = Arguments;
			public PackageCheckResult VerifyPackageOutput(UnrealAppConfig ClientConfig) => throw new NotSupportedException();
			public IPackageRemovalCheck RemovalCheck => Removal ?? NoPackageRemoval.Instance;
		}

		private sealed class FakeRemoval : IPackageRemovalCheck
		{
			public Func<PackageCheckResult> Result = () => new PackageCheckResult();
			public bool bCalled;

			public PackageCheckResult RemoveAndVerify(IAppInstall ClientInstall)
			{
				bCalled = true;
				return Result();
			}
		}

		/// <summary>Runs the removal check the way the node does; returns the reported result and the interrupt, one of them null</summary>
		private static (PackageCheckResult? Reported, string? Interrupt) RunRemoval(IPackageVerifier Verifier)
		{
			PackageCheckResult? Reported = null;
			string? Interrupt = null;
			PackagedSmokeTestRules.RunPackageCheck(LaunchOnPackageRemoval.CreateCheck(Verifier, () => null!, Result => Reported = Result), Reason => Interrupt = Reason);
			return (Reported, Interrupt);
		}

		[TestMethod]
		public void SelectVerifier_ByName_AppliesTheTestArguments()
		{
			FakeVerifier Fake = new FakeVerifier();
			string[] Arguments = { "-PackageVerifier=FakeAndroid", "-Other" };
			IPackageVerifier Selected = LaunchOnPackageRemoval.SelectVerifier(new IPackageVerifier[] { Fake }, UnrealTargetPlatform.Android, "FakeAndroid", Arguments);
			Assert.AreSame(Fake, Selected);
			CollectionAssert.AreEqual(Arguments, Fake.AppliedArguments);
		}

		[TestMethod]
		public void WithPackageHost_NoneGiven_AddsTheHost()
		{
			// Launch On packages on this machine, so the Android verifier gets the host the test list never passes (phone run, Dec 15)
			string[] Arguments = LaunchOnPackageRemoval.WithPackageHost(new[] { "-Other" }, UnrealTargetPlatform.Win64);
			CollectionAssert.AreEqual(new[] { "-Other", "-PackageHost=Win64" }, Arguments);
		}

		[TestMethod]
		public void WithPackageHost_OneGiven_KeepsIt()
		{
			string[] Given = { "-packagehost=Linux" };
			CollectionAssert.AreEqual(Given, LaunchOnPackageRemoval.WithPackageHost(Given, UnrealTargetPlatform.Win64));
		}

		[TestMethod]
		public void SelectVerifier_UnnamedWithOnlyAProjectVerifier_Throws()
		{
			// Same rule as UE.PackagedSmokeTest: without a name only engine verifiers are chosen by platform
			Assert.ThrowsExactly<PackageVerifierException>(() => LaunchOnPackageRemoval.SelectVerifier(new IPackageVerifier[] { new FakeVerifier() }, UnrealTargetPlatform.Android, "", Array.Empty<string>()));
		}

		[TestMethod]
		public void SelectVerifier_UnknownName_Throws()
		{
			Assert.ThrowsExactly<PackageVerifierException>(() => LaunchOnPackageRemoval.SelectVerifier(new IPackageVerifier[] { new FakeVerifier() }, UnrealTargetPlatform.Android, "Nope", Array.Empty<string>()));
		}

		[TestMethod]
		public void Removal_PackageStillListed_IsReportedAndFails()
		{
			FakeRemoval Removal = new FakeRemoval();
			Removal.Result = () =>
			{
				PackageCheckResult Result = new PackageCheckResult();
				Result.AddFailure("Package removal check: {Package} is still installed", "com.example.game");
				return Result;
			};

			(PackageCheckResult? Reported, string? Interrupt) = RunRemoval(new FakeVerifier { Removal = Removal });

			Assert.IsTrue(Removal.bCalled);
			Assert.IsNull(Interrupt);
			LaunchOnCheckResult Check = LaunchOnPackageRemoval.ToCheckResult(Reported!);
			Assert.IsFalse(Check.bPassed);
			StringAssert.Contains(Check.Reason, "com.example.game is still installed");
		}

		[TestMethod]
		public void Removal_Removed_Passes()
		{
			FakeRemoval Removal = new FakeRemoval();
			Removal.Result = () =>
			{
				PackageCheckResult Result = new PackageCheckResult();
				Result.AddInfo("Package removal check: removed");
				Result.AddWarning("Package removal check: slow uninstall");
				return Result;
			};

			(PackageCheckResult? Reported, string? Interrupt) = RunRemoval(new FakeVerifier { Removal = Removal });

			Assert.IsNull(Interrupt);
			Assert.IsTrue(LaunchOnPackageRemoval.ToCheckResult(Reported!).bPassed, "A warning alone does not fail the removal");
		}

		[TestMethod]
		public void Removal_PlatformWithNothingToRemove_Passes()
		{
			(PackageCheckResult? Reported, string? Interrupt) = RunRemoval(new FakeVerifier());
			Assert.IsNull(Interrupt);
			Assert.IsTrue(LaunchOnPackageRemoval.ToCheckResult(Reported!).bPassed);
		}

		[TestMethod]
		public void Removal_NoFindings_IsAnInterrupt()
		{
			(PackageCheckResult? Reported, string? Interrupt) = RunRemoval(new FakeVerifier { Removal = new FakeRemoval() });
			Assert.IsNull(Reported, "A removal check that looked at nothing must not pass");
			StringAssert.Contains(Interrupt, "no findings");
		}

		[TestMethod]
		public void Removal_CannotRun_IsAnInterrupt()
		{
			FakeRemoval Removal = new FakeRemoval();
			Removal.Result = () => throw new PackageVerifierException("adb could not list packages");
			(PackageCheckResult? Reported, string? Interrupt) = RunRemoval(new FakeVerifier { Removal = Removal });
			Assert.IsNull(Reported);
			StringAssert.Contains(Interrupt, "adb could not list packages");
		}

		[TestMethod]
		public void Removal_UnexpectedException_IsAnInterruptNamingTheCheck()
		{
			FakeRemoval Removal = new FakeRemoval();
			Removal.Result = () => throw new InvalidOperationException("boom");
			(_, string? Interrupt) = RunRemoval(new FakeVerifier { Removal = Removal });
			StringAssert.Contains(Interrupt, LaunchOnPackageRemoval.CheckName);
			StringAssert.Contains(Interrupt, "boom");
		}

		[TestMethod]
		public void ToCheckResult_Null_Throws()
		{
			Assert.ThrowsExactly<ArgumentNullException>(() => LaunchOnPackageRemoval.ToCheckResult(null!));
		}
	}
}
