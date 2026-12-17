// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool;

namespace Gauntlet.Tests.LaunchOn
{
	/// <summary>
	/// LaunchOnStagedCommandLine: reading the command line Launch On staged (only this run's, from one stage directory), adding it to
	/// the client's, and checking the client's logged command line holds it. Each read failure fails closed. No build, no device.
	/// </summary>
	[TestClass]
	public sealed class LaunchOnStagedCommandLineTests
	{
		private const string LaunchOnLine = "../../../MyProject/MyProject.uproject -iterative -ZenStoreHost=127.0.0.1 -ZenStoreProject=MyProject.abc";
		private const string RunId = "0f8fad5b-d9cb-469f-a165-70867728950e";

		private string StagedBuilds = null!;

		[TestInitialize]
		public void Setup()
		{
			StagedBuilds = Path.Combine(Path.GetTempPath(), "LaunchOnStagedCommandLineTests", Guid.NewGuid().ToString("N"));
			Directory.CreateDirectory(StagedBuilds);
		}

		[TestCleanup]
		public void Cleanup()
		{
			if (Directory.Exists(StagedBuilds))
			{
				Directory.Delete(StagedBuilds, true);
			}
		}

		private static bool IsAndroid(string Name) => Name.StartsWith("Android", StringComparison.OrdinalIgnoreCase);

		private string Stage(string Platform, string Content, DateTime? WrittenUtc = null)
		{
			string Dir = Path.Combine(StagedBuilds, Platform);
			Directory.CreateDirectory(Dir);
			string FilePath = Path.Combine(Dir, LaunchOnStagedCommandLine.FileName);
			File.WriteAllText(FilePath, Content);
			if (WrittenUtc.HasValue)
			{
				File.SetLastWriteTimeUtc(FilePath, WrittenUtc.Value);
			}
			return FilePath;
		}

		private static readonly DateTime RunStart = new DateTime(2026, 12, 14, 10, 0, 0, DateTimeKind.Utc);

		[TestMethod]
		public void GetStagedBuildsDirectory_IsTheProjectsSavedStagedBuilds()
		{
			Assert.AreEqual(Path.Combine("P", "Saved", "StagedBuilds"), LaunchOnStagedCommandLine.GetStagedBuildsDirectory("P"));
		}

		[TestMethod]
		public void ReadNewest_ReturnsThisRunsTrimmedLine()
		{
			Stage("Android", "  " + LaunchOnLine + "    \r\n", RunStart.AddMinutes(5));
			Assert.AreEqual(LaunchOnLine, LaunchOnStagedCommandLine.ReadNewest(StagedBuilds, IsAndroid, RunStart));
		}

		[TestMethod]
		public void ReadNewest_IgnoresOtherPlatformsStageDirectories()
		{
			Stage("Android", LaunchOnLine, RunStart.AddMinutes(5));
			Stage("Windows", "-other", RunStart.AddMinutes(6));
			Assert.AreEqual(LaunchOnLine, LaunchOnStagedCommandLine.ReadNewest(StagedBuilds, IsAndroid, RunStart));
		}

		[TestMethod]
		public void ReadNewest_TakesTheOnlyFreshFileWhenAnOlderRunLeftAnother()
		{
			Stage("Android_ASTC", "-old", RunStart.AddDays(-1));
			Stage("Android", LaunchOnLine, RunStart.AddMinutes(5));
			Assert.AreEqual(LaunchOnLine, LaunchOnStagedCommandLine.ReadNewest(StagedBuilds, IsAndroid, RunStart));
		}

		[TestMethod]
		public void ReadNewest_FailsClosedWithoutAStagedBuildsDirectory()
		{
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnStagedCommandLine.ReadNewest(Path.Combine(StagedBuilds, "Missing"), IsAndroid, RunStart));
			StringAssert.Contains(Ex.Message, "no stage directory");
		}

		[TestMethod]
		public void ReadNewest_FailsClosedWhenNothingWasStagedForThePlatform()
		{
			Stage("Windows", LaunchOnLine, RunStart.AddMinutes(5));
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnStagedCommandLine.ReadNewest(StagedBuilds, IsAndroid, RunStart));
			StringAssert.Contains(Ex.Message, "no UECommandLine.txt");
		}

		[TestMethod]
		public void ReadNewest_FailsClosedOnAnEarlierRunsFile()
		{
			Stage("Android", LaunchOnLine, RunStart.AddSeconds(-1));
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnStagedCommandLine.ReadNewest(StagedBuilds, IsAndroid, RunStart));
			StringAssert.Contains(Ex.Message, "older than the run");
		}

		[TestMethod]
		public void ReadNewest_FailsClosedWhenTwoStageDirectoriesAreFresh()
		{
			Stage("Android", LaunchOnLine, RunStart.AddMinutes(5));
			Stage("Android_ASTC", LaunchOnLine, RunStart.AddMinutes(6));
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnStagedCommandLine.ReadNewest(StagedBuilds, IsAndroid, RunStart));
			StringAssert.Contains(Ex.Message, "2 stage directories");
		}

		[TestMethod]
		public void ReadNewest_FailsClosedOnAnEmptyFile()
		{
			Stage("Android", "   \r\n", RunStart.AddMinutes(5));
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnStagedCommandLine.ReadNewest(StagedBuilds, IsAndroid, RunStart));
			StringAssert.Contains(Ex.Message, "empty command line");
		}

		[TestMethod]
		public void NoLaunchOnCommandLine_FailsClosed()
		{
			Assert.ThrowsExactly<LaunchOnException>(() => NoLaunchOnCommandLine.Instance.ReadStagedCommandLine(StagedBuilds, RunStart));
		}

		[TestMethod]
		public void Select_FallsBackToTheFailClosedDefault()
		{
			Assert.AreSame(NoLaunchOnCommandLine.Instance, LaunchOnCommandLineSources.Select(Array.Empty<ILaunchOnCommandLineSource>(), UnrealTargetPlatform.Win64));
		}

		[TestMethod]
		public void ApplyTo_PutsLaunchOnsProjectFirstAndKeepsGauntletsSwitches()
		{
			GauntletCommandLine Client = new GauntletCommandLine();
			Client.AddRawCommandline("-log -LaunchOnRunId=" + RunId + " -ZenStoreHost=gauntlet");
			LaunchOnStagedCommandLine.ApplyTo(Client, LaunchOnLine);

			Assert.AreEqual("../../../MyProject/MyProject.uproject", Client.Project);
			string Full = Client.GenerateFullCommandLine();
			StringAssert.StartsWith(Full, "\"../../../MyProject/MyProject.uproject\" ");
			StringAssert.Contains(Full, "-iterative");
			StringAssert.Contains(Full, "-ZenStoreProject=MyProject.abc");
			StringAssert.Contains(Full, "-LaunchOnRunId=" + RunId);
			// Gauntlet's value wins a conflict; the check below then names the switch
			StringAssert.Contains(Full, "-ZenStoreHost=gauntlet");
		}

		[TestMethod]
		public void ApplyTo_KeepsAMapAndLaterArgumentsThatAreNotSwitches()
		{
			GauntletCommandLine Client = new GauntletCommandLine();
			LaunchOnStagedCommandLine.ApplyTo(Client, "Proj.uproject /Game/Maps/Entry Extra -iterative");
			Assert.AreEqual("Proj.uproject", Client.Project);
			Assert.AreEqual("/Game/Maps/Entry", Client.GameMap);
			StringAssert.Contains(Client.GenerateFullCommandLine(), "Extra");
		}

		[TestMethod]
		public void ApplyTo_AppendsLaunchOnsExecCmdsToGauntlets()
		{
			GauntletCommandLine Client = new GauntletCommandLine();
			Client.AddRawCommandline("-ExecCmds=\"Automation SoftQuit\"");
			LaunchOnStagedCommandLine.ApplyTo(Client, "Proj.uproject -ExecCmds=\"stat fps\"");
			string Full = Client.GenerateFullCommandLine();
			StringAssert.Contains(Full, "Automation SoftQuit");
			StringAssert.Contains(Full, "stat fps");
		}

		[TestMethod]
		public void Check_PassesWhenTheClientLoggedEveryLaunchOnArgument()
		{
			string Log = "LogInit: Display: Booting\nLogInit: Command Line: \"../../../MyProject/MyProject.uproject\" -log -iterative -zenstorehost=127.0.0.1 -ZenStoreProject=MyProject.abc -LaunchOnRunId=" + RunId + "\nLogExit: done";
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(Log, LaunchOnLine);
			Assert.IsTrue(Result.bPassed, Result.Reason);
		}

		[TestMethod]
		public void Check_NamesMissingSwitchesWithoutTheirValues()
		{
			string Log = "LogInit: Command Line: ../../../MyProject/MyProject.uproject -iterative -ZenStoreHost=10.1.2.3";
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(Log, LaunchOnLine);
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "2 of its 4 arguments");
			StringAssert.Contains(Result.Reason, "-ZenStoreHost");
			StringAssert.Contains(Result.Reason, "-ZenStoreProject");
			Assert.IsFalse(Result.Reason.Contains("127.0.0.1"), Result.Reason);
			Assert.IsFalse(Result.Reason.Contains("10.1.2.3"), Result.Reason);
		}

		[TestMethod]
		public void Check_NamesAMissingProjectByItsRole()
		{
			string Log = "LogInit: Command Line: ../../../Other/Other.uproject -iterative -ZenStoreHost=127.0.0.1 -ZenStoreProject=MyProject.abc";
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(Log, LaunchOnLine);
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "the project argument");
			Assert.IsFalse(Result.Reason.Contains("MyProject.uproject"), Result.Reason);
		}

		[TestMethod]
		public void Check_FailsWithoutALogInitCommandLine()
		{
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine("LogInit: Display: Booting", LaunchOnLine);
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "no 'LogInit: Command Line:' line");
		}

		[TestMethod]
		public void Check_FailsWhenNoLaunchOnLineWasRead()
		{
			Assert.IsFalse(LaunchOnStagedCommandLine.CheckClientCommandLine("LogInit: Command Line: -log", "").bPassed);
			Assert.IsFalse(LaunchOnStagedCommandLine.CheckClientCommandLine("LogInit: Command Line: -log", null!).bPassed);
		}

		[TestMethod]
		public void Check_FailsWhenTheClientTookADifferentValue()
		{
			string Log = "LogInit: Command Line: ../../../MyProject/MyProject.uproject -iterative -ZenStoreHost=gauntlet -ZenStoreProject=MyProject.abc";
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(Log, LaunchOnLine);
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "(-ZenStoreHost)");
		}

		[TestMethod]
		public void GetStagedBuildsDirectory_FailsClosedWithoutAProjectDirectory()
		{
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnStagedCommandLine.GetStagedBuildsDirectory(""));
			StringAssert.Contains(Ex.Message, "no project path");
			Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnStagedCommandLine.GetStagedBuildsDirectory(null!));
		}

		/// <summary>The client's command line as UE.LaunchOn builds it, before Launch On's is added</summary>
		private static GauntletCommandLine GauntletClient(string Extra = "")
		{
			GauntletCommandLine Client = new GauntletCommandLine();
			Client.AddRawCommandline($"-log -ExecCmds=\"Automation SoftQuit\" -{LaunchOnCommandLine.RunIdSwitch}={RunId} {Extra}");
			return Client;
		}

		/// <summary>What the client logs when it runs with the merged command line</summary>
		private static string LoggedBy(GauntletCommandLine Client)
		{
			return "LogInit: Display: Booting\nLogInit: Command Line: " + Client.GenerateFullCommandLine() + "\nLogExit: done";
		}

		[TestMethod]
		public void RoundTrip_PassesForAClientLaunchedWithTheMergedLine()
		{
			GauntletCommandLine Client = GauntletClient();
			LaunchOnStagedCommandLine.ApplyTo(Client, LaunchOnLine);
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(LoggedBy(Client), LaunchOnLine);
			Assert.IsTrue(Result.bPassed, Result.Reason);
		}

		[TestMethod]
		public void RoundTrip_FailsOnAConflictGauntletsValueWon()
		{
			GauntletCommandLine Client = GauntletClient("-ZenStoreHost=gauntlet");
			LaunchOnStagedCommandLine.ApplyTo(Client, LaunchOnLine);
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(LoggedBy(Client), LaunchOnLine);
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "1 of its 4 arguments");
			StringAssert.Contains(Result.Reason, "(-ZenStoreHost)");
		}

		[TestMethod]
		public void RoundTrip_PassesWhenLaunchOnsExecCmdsWereAppendedToGauntlets()
		{
			const string Staged = "Proj.uproject /Game/Maps/Entry -ExecCmds=\"stat fps, stat unit\" -iterative";
			GauntletCommandLine Client = GauntletClient();
			LaunchOnStagedCommandLine.ApplyTo(Client, Staged);
			StringAssert.Contains(Client.GenerateFullCommandLine(), "Automation SoftQuit");
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(LoggedBy(Client), Staged);
			Assert.IsTrue(Result.bPassed, Result.Reason);
		}

		/// <summary>
		/// A client log written by hand in the engine's format, not built from the merge: FApp::PrintStartupLogMessages (App.cpp) logs
		/// "Command Line: " at Log verbosity in LogInit, and the log file adds the [time][frame] prefix (OutputDeviceHelper.cpp)
		/// </summary>
		private const string EngineClientLog =
			"[2026.12.14-10.00.05:321][  0]LogInit: Build Configuration: Development\r\n" +
			"[2026.12.14-10.00.05:321][  0]LogInit: Command Line: ../../../MyProject/MyProject.uproject -iterative -ZenStoreHost=127.0.0.1 -ZenStoreProject=MyProject.abc -log -ExecCmds=\"Automation SoftQuit\" -LaunchOnRunId=" + RunId + "\r\n" +
			"[2026.12.14-10.00.05:322][  0]LogInit: Base Directory: /data/user/0/com.YourCompany.MyProject/files/UnrealGame/MyProject/MyProject/Binaries/Android/\r\n";

		[TestMethod]
		public void Check_PassesOnAClientLogInTheEnginesFormat()
		{
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(EngineClientLog, LaunchOnLine);
			Assert.IsTrue(Result.bPassed, Result.Reason);
		}

		[TestMethod]
		public void Check_FailsOnAClientLogInTheEnginesFormatWithoutLaunchOnsSwitch()
		{
			string Log = EngineClientLog.Replace(" -ZenStoreHost=127.0.0.1", "");
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(Log, LaunchOnLine);
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "(-ZenStoreHost)");
		}

		[TestMethod]
		public void Check_FailsOnAClientLogInTheEnginesFormatWithAnotherValue()
		{
			string Log = EngineClientLog.Replace("-ZenStoreProject=MyProject.abc", "-ZenStoreProject=Other");
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(Log, LaunchOnLine);
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "(-ZenStoreProject)");
		}

		[TestMethod]
		public void Check_FailsWhenAnExecCmdsElementIsMissingFromTheLoggedOne()
		{
			string Log = "LogInit: Command Line: Proj.uproject -ExecCmds=\"Automation SoftQuit,stat fps\"";
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(Log, "Proj.uproject -ExecCmds=\"stat fps,stat unit\"");
			Assert.IsFalse(Result.bPassed);
			StringAssert.Contains(Result.Reason, "(-ExecCmds)");
		}

		[TestMethod]
		public void Check_AcceptsOnlyAppendedSwitchesAsElements()
		{
			// A switch Gauntlet replaces must match whole: a logged "a,b" does not hold a staged "a"
			string Log = "LogInit: Command Line: Proj.uproject -ini:Engine:[Core.Log]:LogX=Verbose,LogY=Log";
			Assert.IsFalse(LaunchOnStagedCommandLine.CheckClientCommandLine(Log, "Proj.uproject -ini:Engine:[Core.Log]:LogX=Verbose").bPassed);
		}

		[TestMethod]
		public void ApplyTo_AHyphenInTheMapAddsNoSwitch()
		{
			const string Staged = "Proj.uproject /Game/Maps/My-Map -iterative";
			GauntletCommandLine Client = GauntletClient();
			LaunchOnStagedCommandLine.ApplyTo(Client, Staged);
			Assert.AreEqual("/Game/Maps/My-Map", Client.GameMap);
			Assert.IsFalse(Client.HasParam("Map"), Client.GenerateFullCommandLine());
			Assert.IsTrue(Client.HasParam("iterative"));
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine(LoggedBy(Client), Staged);
			Assert.IsTrue(Result.bPassed, Result.Reason);
		}

		[TestMethod]
		public void GetStagedMap_IsTheSecondArgumentThatIsNotASwitch()
		{
			Assert.AreEqual("/Game/Maps/Entry", LaunchOnStagedCommandLine.GetStagedMap("Proj.uproject -iterative /Game/Maps/Entry"));
			Assert.IsNull(LaunchOnStagedCommandLine.GetStagedMap("Proj.uproject -iterative"));
			Assert.IsNull(LaunchOnStagedCommandLine.GetStagedMap(null!));
		}

		[TestMethod]
		public void ChooseExpectedMap_StagedMapWinsOverMapAndMapOverride()
		{
			const string Staged = "Proj.uproject /Game/Maps/Bar -iterative";
			(string StartFromMap, string StartFromMapSource) = UE.PackagedSmokeTestRules.ChooseExpectedMap("", "", "Foo");
			Assert.AreEqual(("Bar", LaunchOnStagedCommandLine.StagedLineSource), LaunchOnStagedCommandLine.ChooseExpectedMap("", StartFromMap, StartFromMapSource, Staged));

			(string StartFromOverride, string StartFromOverrideSource) = UE.PackagedSmokeTestRules.ChooseExpectedMap("", "/Game/Maps/Override", "Foo");
			Assert.AreEqual(("Bar", LaunchOnStagedCommandLine.StagedLineSource), LaunchOnStagedCommandLine.ChooseExpectedMap("", StartFromOverride, StartFromOverrideSource, Staged));
		}

		[TestMethod]
		public void ChooseExpectedMap_AgreesWithTheMapTheClientLaunchesWith()
		{
			const string Staged = "Proj.uproject /Game/Maps/Bar.Bar -iterative";
			GauntletCommandLine Client = GauntletClient();
			Client.GameMap = "Foo";
			LaunchOnStagedCommandLine.ApplyTo(Client, Staged);
			(string Map, _) = LaunchOnStagedCommandLine.ChooseExpectedMap("", "Foo", "the client's launch map", Staged);
			Assert.AreEqual(UE.PackagedSmokeTestRules.GetShortMapName(Client.GameMap), Map);
		}

		[TestMethod]
		public void ChooseExpectedMap_KeepsAnExplicitExpectedMapThatNamesTheStagedMap()
		{
			// A lower-case -ExpectedMap still yields the staged spelling the client loads
			Assert.AreEqual(("Bar", "-ExpectedMap"), LaunchOnStagedCommandLine.ChooseExpectedMap("bar", "bar", "-ExpectedMap", "Proj.uproject /Game/Maps/Bar"));
		}

		[TestMethod]
		public void ChooseExpectedMap_FailsClosedWhenAnExplicitExpectedMapConflicts()
		{
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnStagedCommandLine.ChooseExpectedMap("Foo", "Foo", "-ExpectedMap", "Proj.uproject /Game/Maps/Bar"));
			StringAssert.Contains(Ex.Message, "-ExpectedMap=Foo conflicts with the map Launch On staged (Bar)");
		}

		[TestMethod]
		public void ChooseExpectedMap_WithoutAStagedMapKeepsTheStartMap()
		{
			Assert.AreEqual(("Foo", "the client's launch map"), LaunchOnStagedCommandLine.ChooseExpectedMap("", "Foo", "the client's launch map", "Proj.uproject -iterative"));
			Assert.AreEqual(("Foo", "-ExpectedMap"), LaunchOnStagedCommandLine.ChooseExpectedMap("Foo", "Foo", "-ExpectedMap", "Proj.uproject -iterative"));
			(string NoMap, string NoSource) = LaunchOnStagedCommandLine.ChooseExpectedMap("", "", "", "Proj.uproject -iterative");
			Assert.IsNull(NoMap);
			Assert.IsNull(NoSource);
		}

		[TestMethod]
		public void MergeInto_ASecondPassDoesNotKeepTheFirstPassesSwitches()
		{
			UnrealAppConfig AppConfig = new UnrealAppConfig { CommandLineParams = GauntletClient() };
			LaunchOnPreMergeCommandLine PreMerge = new LaunchOnPreMergeCommandLine();

			LaunchOnStagedCommandLine.MergeInto(AppConfig, PreMerge.Capture(AppConfig), "Proj.uproject /Game/Maps/One -ZenStoreHost=10.0.0.1 -PassOneOnly -ExecCmds=\"stat fps\"");
			StringAssert.Contains(AppConfig.CommandLine, "-PassOneOnly");

			// The session hands the same configuration to the next pass
			const string PassTwo = "Proj.uproject /Game/Maps/Two -ZenStoreHost=10.0.0.2";
			LaunchOnStagedCommandLine.MergeInto(AppConfig, PreMerge.Capture(AppConfig), PassTwo);
			string Full = AppConfig.CommandLine;
			Assert.IsFalse(Full.Contains("PassOneOnly"), Full);
			Assert.IsFalse(Full.Contains("10.0.0.1"), Full);
			Assert.IsFalse(Full.Contains("stat fps"), Full);
			Assert.AreEqual("/Game/Maps/Two", AppConfig.CommandLineParams.GameMap);
			StringAssert.Contains(Full, "-LaunchOnRunId=" + RunId);
			LaunchOnCheckResult Result = LaunchOnStagedCommandLine.CheckClientCommandLine("LogInit: Command Line: " + Full, PassTwo);
			Assert.IsTrue(Result.bPassed, Result.Reason);
		}

		[TestMethod]
		public void PreMergeCommandLine_IsTakenAgainForANewConfiguration()
		{
			LaunchOnPreMergeCommandLine PreMerge = new LaunchOnPreMergeCommandLine();
			UnrealAppConfig First = new UnrealAppConfig { CommandLineParams = GauntletClient() };
			LaunchOnStagedCommandLine.MergeInto(First, PreMerge.Capture(First), "Proj.uproject -PassOneOnly");

			UnrealAppConfig Reinstalled = new UnrealAppConfig { CommandLineParams = GauntletClient("-Fresh") };
			GauntletCommandLine Taken = PreMerge.Capture(Reinstalled);
			Assert.IsTrue(Taken.HasParam("Fresh"));
			Assert.IsFalse(Taken.HasParam("PassOneOnly"));
			Assert.AreNotSame(Reinstalled.CommandLineParams, Taken);
		}
	}
}
