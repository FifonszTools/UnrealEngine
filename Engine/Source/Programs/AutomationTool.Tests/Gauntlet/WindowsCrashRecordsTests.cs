// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Globalization;
using System.Text;
using Gauntlet;
using Microsoft.VisualStudio.TestTools.UnitTesting;

namespace AutomationTool.Tests.Gauntlet
{
	[TestClass]
	public sealed class WindowsCrashRecordsTests
	{
		/// <summary>
		/// What 'wevtutil qe Application /f:xml' printed for a process that called __fastfail(2) on Windows 11, then an event of another process
		/// </summary>
		private const string NamedEventsXml =
			"<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'><System><Provider Name='Application Error' Guid='{a0e9b465-b939-57d7-b27d-95d8e925ff57}'/><EventID>1000</EventID><Version>0</Version><Level>2</Level><Task>100</Task><Opcode>0</Opcode><Keywords>0x8000000000000000</Keywords><TimeCreated SystemTime='2026-10-05T17:06:38.0357269Z'/><EventRecordID>10306</EventRecordID><Correlation/><Execution ProcessID='5896' ThreadID='55596'/><Channel>Application</Channel><Computer>TESTMACHINE</Computer><Security UserID='S-1-5-21-0-0-0-1001'/></System>"
			+ "<EventData><Data Name='AppName'>fastfail.exe</Data><Data Name='AppVersion'>0.0.0.0</Data><Data Name='AppTimeStamp'>6ac3d903</Data><Data Name='ModuleName'>fastfail.exe</Data><Data Name='ModuleVersion'>0.0.0.0</Data><Data Name='ModuleTimeStamp'>6ac3d903</Data><Data Name='ExceptionCode'>c0000409</Data><Data Name='FaultingOffset'>0000000000007227</Data><Data Name='ProcessId'>0xaaf8</Data><Data Name='ProcessCreationTime'>0x1dd54ebe2215e54</Data><Data Name='AppPath'>D:\\tmp\\fastfail.exe</Data><Data Name='ModulePath'>D:\\tmp\\fastfail.exe</Data><Data Name='IntegratorReportId'>d482e958-3f98-4cd2-9c8c-a373cfd323d8</Data><Data Name='PackageFullName'></Data><Data Name='PackageRelativeAppId'></Data></EventData></Event>"
			+ "<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'><System><Provider Name='Application Error'/><EventID>1000</EventID><TimeCreated SystemTime='2026-10-05T17:01:02.0000000Z'/></System>"
			+ "<EventData><Data Name='AppName'>Other.exe</Data><Data Name='AppVersion'>1.0.0.0</Data><Data Name='AppTimeStamp'>00000000</Data><Data Name='ModuleName'>ntdll.dll</Data><Data Name='ModuleVersion'>10.0.26100.1</Data><Data Name='ModuleTimeStamp'>00000000</Data><Data Name='ExceptionCode'>c0000005</Data><Data Name='FaultingOffset'>00000000000a1b2c</Data><Data Name='ProcessId'>0x10</Data><Data Name='ProcessCreationTime'>0x0</Data><Data Name='AppPath'>C:\\Other.exe</Data><Data Name='ModulePath'>C:\\Windows\\SYSTEM32\\ntdll.dll</Data><Data Name='IntegratorReportId'>11111111-2222-3333-4444-555555555555</Data></EventData></Event>";

		/// <summary>
		/// The same crash as older Windows versions log it, with the event data in positional order and no names
		/// </summary>
		private const string UnnamedEventXml =
			"<Event xmlns='http://schemas.microsoft.com/win/2004/08/events/event'><System><Provider Name='Application Error'/><EventID Qualifiers='0'>1000</EventID></System>"
			+ "<EventData><Data>fastfail.exe</Data><Data>0.0.0.0</Data><Data>6ac3d903</Data><Data>fastfail.exe</Data><Data>0.0.0.0</Data><Data>6ac3d903</Data><Data>c0000409</Data><Data>0000000000007227</Data><Data>aaf8</Data><Data>01dd54ebe2215e54</Data><Data>D:\\tmp\\fastfail.exe</Data><Data>D:\\tmp\\fastfail.exe</Data><Data>d482e958-3f98-4cd2-9c8c-a373cfd323d8</Data></EventData></Event>";

		/// <summary>
		/// An excerpt of the Report.wer Windows wrote for the same crash
		/// </summary>
		private const string FailFastReport =
			"Version=1\r\nEventType=BEX64\r\nReportIdentifier=04cefb6f-4a02-4909-ae34-1166170c5556\r\nIntegratorReportIdentifier=d482e958-3f98-4cd2-9c8c-a373cfd323d8\r\nNsAppName=fastfail.exe\r\n"
			+ "Sig[0].Name=Application Name\r\nSig[0].Value=fastfail.exe\r\nSig[3].Name=Fault Module Name\r\nSig[3].Value=fastfail.exe\r\nSig[6].Name=Exception Offset\r\nSig[6].Value=0000000000007227\r\n"
			+ "Sig[7].Name=Exception Code\r\nSig[7].Value=c0000409\r\nSig[8].Name=Exception Data\r\nSig[8].Value=0000000000000002\r\n"
			+ "DynamicSig[1].Name=OS Version\r\nDynamicSig[1].Value=10.0.26200.2.0.0.256.4\r\n";

		private static readonly DateTime FixtureProcessCreationTime = DateTime.FromFileTimeUtc(0x1dd54ebe2215e54);
		private static readonly DateTime BeforeTheFixtureCrash = new DateTime(2026, 10, 5, 17, 0, 0, DateTimeKind.Utc);

		[TestMethod]
		[DataRow(unchecked((int)0xC0000409), true, "fail-fast")]
		[DataRow(unchecked((int)0xC0000005), true, "access violation")]
		[DataRow(unchecked((int)0xC00000FD), true, "stack overflow")]
		[DataRow(unchecked((int)0xE06D7363), true, "unhandled C++ exception (customer bit)")]
		[DataRow(unchecked((int)0x80000003), true, "unhandled breakpoint (warning severity)")]
		[DataRow(0x40010005, false, "DBG_CONTROL_C (informational)")]
		[DataRow(0, false, "clean exit")]
		[DataRow(1, false, "engine exit after reporting a crash")]
		[DataRow(3, false, "engine exit after a critical error")]
		[DataRow(-1, false, "process killed by Gauntlet (reserved bit set)")]
		[DataRow(777003, false, "crash reporter crashed")]
		[DataRow(unchecked((int)0xC000013A), false, "Ctrl-C")]
		public void IsCrashExitCode_AcceptsOnlyNtStatusCrashCodes(int ExitCode, bool bExpected, string Case)
		{
			Assert.AreEqual(bExpected, WindowsCrashRecords.IsCrashExitCode(ExitCode), Case);
		}

		[TestMethod]
		public void ParseApplicationErrorEvents_ReadsNamedEventData()
		{
			List<WindowsCrashRecords.ApplicationErrorEvent> Events = WindowsCrashRecords.ParseApplicationErrorEvents(NamedEventsXml);

			Assert.AreEqual(2, Events.Count);
			WindowsCrashRecords.ApplicationErrorEvent FailFast = Events[0];
			Assert.AreEqual("fastfail.exe", FailFast.AppName);
			Assert.AreEqual("fastfail.exe", FailFast.ModuleName);
			Assert.AreEqual("0.0.0.0", FailFast.ModuleVersion);
			Assert.AreEqual(0xC0000409u, FailFast.ExceptionCode);
			Assert.AreEqual(0x7227ul, FailFast.FaultingOffset);
			Assert.AreEqual(0xaaf8, FailFast.ProcessId);
			Assert.AreEqual(FixtureProcessCreationTime, FailFast.ProcessCreationTimeUtc, "the creation time is kept to the tick, the event must match the launch to the tick");
			Assert.AreEqual("D:\\tmp\\fastfail.exe", FailFast.AppPath);
			Assert.AreEqual("d482e958-3f98-4cd2-9c8c-a373cfd323d8", FailFast.ReportId);
			Assert.IsTrue(WindowsCrashRecords.IsFailFast(FailFast.ExceptionCode));

			Assert.AreEqual("ntdll.dll", Events[1].ModuleName);
			Assert.AreEqual(0xC0000005u, Events[1].ExceptionCode);
			Assert.IsFalse(WindowsCrashRecords.IsFailFast(Events[1].ExceptionCode));
			Assert.IsNull(Events[1].ProcessCreationTimeUtc, "a zero creation time is unknown");
		}

		[TestMethod]
		public void ParseApplicationErrorEvents_ReadsUnnamedEventData()
		{
			List<WindowsCrashRecords.ApplicationErrorEvent> Events = WindowsCrashRecords.ParseApplicationErrorEvents(UnnamedEventXml);

			Assert.AreEqual(1, Events.Count);
			Assert.AreEqual("fastfail.exe", Events[0].ModuleName);
			Assert.AreEqual(0xC0000409u, Events[0].ExceptionCode);
			Assert.AreEqual(0x7227ul, Events[0].FaultingOffset);
			Assert.AreEqual(0xaaf8, Events[0].ProcessId);
			Assert.AreEqual(FixtureProcessCreationTime, Events[0].ProcessCreationTimeUtc);
			Assert.AreEqual("d482e958-3f98-4cd2-9c8c-a373cfd323d8", Events[0].ReportId);
		}

		[TestMethod]
		[DataRow("", "no output")]
		[DataRow("\r\n", "blank output")]
		[DataRow("The specified channel could not be found.", "a diagnostic instead of XML")]
		[DataRow("<Event><System>", "truncated XML")]
		public void ParseApplicationErrorEvents_ReturnsNothingWhenThereAreNoEvents(string WevtutilOutput, string Case)
		{
			Assert.AreEqual(0, WindowsCrashRecords.ParseApplicationErrorEvents(WevtutilOutput).Count, Case);
		}

		[TestMethod]
		public void GetWerSignature_FindsSignatureByName()
		{
			Dictionary<string, string> Report = WindowsCrashRecords.ParseWerReport(FailFastReport);

			Assert.AreEqual("d482e958-3f98-4cd2-9c8c-a373cfd323d8", Report["IntegratorReportIdentifier"]);
			Assert.AreEqual("0000000000000002", WindowsCrashRecords.GetWerSignature(Report, "Exception Data"));
			Assert.AreEqual("c0000409", WindowsCrashRecords.GetWerSignature(Report, "Exception Code"));
			Assert.IsNull(WindowsCrashRecords.GetWerSignature(Report, "OS Version"), "dynamic signatures are not report signatures");
			Assert.IsNull(WindowsCrashRecords.GetWerSignature(Report, "Missing"));
		}

		[TestMethod]
		[DataRow("2 (FAST_FAIL_STACK_COOKIE_CHECK_FAILURE)", "0000000000000002")]
		[DataRow("10 (FAST_FAIL_GUARD_ICALL_CHECK_FAILURE)", "000000000000000a")]
		[DataRow("99", "0000000000000063")]
		[DataRow("junk (not a code)", " junk ")]
		[DataRow(null, null)]
		[DataRow(null, "")]
		public void DescribeFailFastCode_NamesKnownCodes(string Expected, string ExceptionData)
		{
			Assert.AreEqual(Expected, WindowsCrashRecords.DescribeFailFastCode(ExceptionData));
		}

		[TestMethod]
		public void SelectCrashEvent_TakesOnlyTheLaunchedProcessWhenItIsKnown()
		{
			List<WindowsCrashRecords.ApplicationErrorEvent> Events = WindowsCrashRecords.ParseApplicationErrorEvents(NamedEventsXml);

			Assert.AreSame(Events[0], WindowsCrashRecords.SelectCrashEvent(Events, 0xaaf8, "fastfail.exe", BeforeTheFixtureCrash));
			Assert.IsNull(WindowsCrashRecords.SelectCrashEvent(Events, 0x1234, "fastfail.exe", BeforeTheFixtureCrash), "another process of the same executable is not this role's crash");
			Assert.IsNull(WindowsCrashRecords.SelectCrashEvent(Events, 0x10, "fastfail.exe", BeforeTheFixtureCrash), "the pid's event names another executable and has no creation time to rule it out");
		}

		[TestMethod]
		public void SelectCrashEvent_SkipsAnEarlierProcessThatHadTheSamePid()
		{
			List<WindowsCrashRecords.ApplicationErrorEvent> Events = WindowsCrashRecords.ParseApplicationErrorEvents(NamedEventsXml);
			DateTime LaunchedAfterTheFixtureCrash = BeforeTheFixtureCrash.AddMinutes(10);

			Assert.IsNull(WindowsCrashRecords.SelectCrashEvent(Events, 0xaaf8, "fastfail.exe", LaunchedAfterTheFixtureCrash), "the process behind the event was created before this role launched");
			Assert.AreSame(Events[1], WindowsCrashRecords.SelectCrashEvent(Events, 0x10, "Other.exe", LaunchedAfterTheFixtureCrash), "an event without a creation time cannot be ruled out");
		}

		[TestMethod]
		public void SelectCrashEvent_TakesOnlyTheProcessWithTheRolesOwnCreationTime()
		{
			List<WindowsCrashRecords.ApplicationErrorEvent> Events = WindowsCrashRecords.ParseApplicationErrorEvents(NamedEventsXml);
			WindowsCrashRecords.ApplicationErrorEvent Fixture = Events[0];
			Assert.IsNotNull(Fixture.ProcessCreationTimeUtc, "the fixture event carries a creation time");
			DateTime Started = Fixture.ProcessCreationTimeUtc.Value;

			Assert.AreSame(Events[0], WindowsCrashRecords.SelectCrashEvent(Events, 0xaaf8, "fastfail.exe", Started, Started));
			Assert.IsNull(WindowsCrashRecords.SelectCrashEvent(Events, 0xaaf8, "fastfail.exe", Started, Started.AddSeconds(1)), "a later process that took the pid is not this role");
			Assert.AreSame(Events[0], WindowsCrashRecords.SelectCrashEvent(Events, 0, "fastfail.exe", Started, Started), "the name path applies the same creation time");
			Assert.IsNull(WindowsCrashRecords.SelectCrashEvent(Events, 0, "fastfail.exe", Started, Started.AddSeconds(1)));
			Assert.AreSame(Events[1], WindowsCrashRecords.SelectCrashEvent(Events, 0x10, "Other.exe", Started, Started), "an event without a creation time cannot be ruled out");
		}

		[TestMethod]
		public void SelectCrashEvent_FallsBackToTheExecutableNameWhenTheProcessIsUnknown()
		{
			List<WindowsCrashRecords.ApplicationErrorEvent> Events = WindowsCrashRecords.ParseApplicationErrorEvents(NamedEventsXml);

			Assert.AreSame(Events[1], WindowsCrashRecords.SelectCrashEvent(Events, 0, "other.exe", BeforeTheFixtureCrash));
			Assert.IsNull(WindowsCrashRecords.SelectCrashEvent(Events, 0, "Missing.exe", BeforeTheFixtureCrash));
			Assert.IsNull(WindowsCrashRecords.SelectCrashEvent(Events, 0, "fastfail.exe", BeforeTheFixtureCrash.AddMinutes(10)), "the executable's earlier process is not this role");
		}

		[TestMethod]
		public void FindLocalDumps_ReturnsOnlyTheProcessDumpWhenTheProcessIsKnown()
		{
			using TempFolder Dumps = new TempFolder("Game.exe.100.dmp", "Game.exe.200.dmp", "Other.exe.100.dmp");

			List<FileInfo> Found = WindowsCrashRecords.FindLocalDumps(Dumps.Root, "Game.exe", 100, DateTime.UtcNow.AddMinutes(-1));

			Assert.AreEqual(1, Found.Count);
			Assert.AreEqual("Game.exe.100.dmp", Found[0].Name);
			Assert.AreEqual(0, WindowsCrashRecords.FindLocalDumps(Dumps.Root, "Game.exe", 300, DateTime.UtcNow.AddMinutes(-1)).Count, "another process's dump is not this role's crash");
		}

		[TestMethod]
		public void FindLocalDumps_ReturnsTheExecutablesDumpsNewestFirstWhenTheProcessIsUnknown()
		{
			using TempFolder Dumps = new TempFolder("Game.exe.100.dmp", "Game.exe.200.dmp", "Other.exe.100.dmp");
			File.SetLastWriteTimeUtc(Path.Combine(Dumps.Root.FullName, "Game.exe.100.dmp"), DateTime.UtcNow.AddSeconds(-30));
			File.SetLastWriteTimeUtc(Path.Combine(Dumps.Root.FullName, "Game.exe.200.dmp"), DateTime.UtcNow);

			List<FileInfo> Found = WindowsCrashRecords.FindLocalDumps(Dumps.Root, "Game.exe", 0, DateTime.UtcNow.AddMinutes(-1));

			CollectionAssert.AreEqual(new[] { "Game.exe.200.dmp", "Game.exe.100.dmp" }, Found.Select(Dump => Dump.Name).ToList());
		}

		[TestMethod]
		public void FindLocalDumps_IgnoresDumpsWrittenBeforeTheLaunch()
		{
			using TempFolder Dumps = new TempFolder("Game.exe.100.dmp");
			File.SetLastWriteTimeUtc(Path.Combine(Dumps.Root.FullName, "Game.exe.100.dmp"), DateTime.UtcNow.AddHours(-1));

			Assert.AreEqual(0, WindowsCrashRecords.FindLocalDumps(Dumps.Root, "Game.exe", 100, DateTime.UtcNow.AddMinutes(-1)).Count);
		}

		[TestMethod]
		public void FindLocalDumps_LeavesADumpStillBeingWrittenForTheNextLook()
		{
			if (!OperatingSystem.IsWindows())
			{
				Assert.Inconclusive("FileShare.None only locks the file on Windows");
			}

			using TempFolder Dumps = new TempFolder("Game.exe.100.dmp");
			using (new FileStream(Path.Combine(Dumps.Root.FullName, "Game.exe.100.dmp"), FileMode.Open, FileAccess.ReadWrite, FileShare.None))
			{
				Assert.AreEqual(0, WindowsCrashRecords.FindLocalDumps(Dumps.Root, "Game.exe", 100, DateTime.UtcNow.AddMinutes(-1)).Count, "WerFault still holds the dump");
			}
			Assert.AreEqual(1, WindowsCrashRecords.FindLocalDumps(Dumps.Root, "Game.exe", 100, DateTime.UtcNow.AddMinutes(-1)).Count);
		}

		[TestMethod]
		public void FindLocalDump_FindsTheLateDumpAndSaysWhetherWerFaultStillHoldsIt()
		{
			if (!OperatingSystem.IsWindows())
			{
				Assert.Inconclusive("FileShare.None only locks the file on Windows");
			}

			using TempFolder Dumps = new TempFolder("Game.exe.100.dmp");
			using (new FileStream(Path.Combine(Dumps.Root.FullName, "Game.exe.100.dmp"), FileMode.Open, FileAccess.ReadWrite, FileShare.None))
			{
				Assert.AreEqual("Game.exe.100.dmp", WindowsCrashRecords.FindLocalDump(Dumps.Root, "Game.exe", 100, DateTime.UtcNow.AddMinutes(-1), out bool bHeld)?.Name, "the dump is found while WerFault holds it");
				Assert.IsTrue(bHeld, "and named as held so the summary can list it");
				Assert.IsNull(WindowsCrashRecords.FindLocalDump(Dumps.Root, "Game.exe", 300, DateTime.UtcNow.AddMinutes(-1), out _), "another process's dump is not this role's");
				Assert.IsNull(WindowsCrashRecords.FindLocalDump(Dumps.Root, "Game.exe", 0, DateTime.UtcNow.AddMinutes(-1), out _), "without a pid there is no dump to take");
			}
			Assert.AreEqual("Game.exe.100.dmp", WindowsCrashRecords.FindLocalDump(Dumps.Root, "Game.exe", 100, DateTime.UtcNow.AddMinutes(-1), out bool bReleasedHeld)?.Name, "a released dump is found too");
			Assert.IsFalse(bReleasedHeld, "and taken as the role's dump");
		}

		[TestMethod]
		public void FindLocalDumps_SeesAFolderCreatedAfterAnEarlierLook()
		{
			using TempFolder Parent = new TempFolder();
			DirectoryInfo Dumps = new DirectoryInfo(Path.Combine(Parent.Root.FullName, "CrashDumps"));
			Assert.AreEqual(0, WindowsCrashRecords.FindLocalDumps(Dumps, "Game.exe", 100, DateTime.UtcNow.AddMinutes(-1)).Count);

			Directory.CreateDirectory(Dumps.FullName);
			File.WriteAllText(Path.Combine(Dumps.FullName, "Game.exe.100.dmp"), "dump");
			Assert.AreEqual(1, WindowsCrashRecords.FindLocalDumps(Dumps, "Game.exe", 100, DateTime.UtcNow.AddMinutes(-1)).Count, "WerFault creates the folder with the first dump");
		}

		[TestMethod]
		public void FindLocalDumps_ReturnsNothingForAMissingFolder()
		{
			DirectoryInfo Missing = new DirectoryInfo(Path.Combine(Path.GetTempPath(), Path.GetRandomFileName()));

			Assert.AreEqual(0, WindowsCrashRecords.FindLocalDumps(Missing, "Game.exe", 100, DateTime.UtcNow).Count);
		}

		[TestMethod]
		public void CopyReportFiles_CopiesWhatItCanAndSkipsHeapDumpsAndLockedFiles()
		{
			if (!OperatingSystem.IsWindows())
			{
				Assert.Inconclusive("FileShare.None only locks the file on Windows");
			}

			using TempFolder Report = new TempFolder("Report.wer", "memory.mdmp", "heap.hdmp", "locked.txt");
			using TempFolder Destination = new TempFolder();
			using (new FileStream(Path.Combine(Report.Root.FullName, "locked.txt"), FileMode.Open, FileAccess.ReadWrite, FileShare.None))
			{
				List<string> Copied = WindowsCrashRecords.CopyReportFiles(Report.Root, Destination.Root.FullName, WindowsCrashRecords.MaxCopyBytes, out List<string> Skipped);

				CollectionAssert.AreEquivalent(new[] { "Report.wer", "memory.mdmp" }, Copied.Select(Path.GetFileName).ToList());
				CollectionAssert.AreEquivalent(new[] { "locked.txt" }, Skipped.Select(Path.GetFileName).ToList(), "a held file is named as not saved; the heap dump is left out by design");
			}
			Assert.IsTrue(File.Exists(Path.Combine(Destination.Root.FullName, "Report.wer")));
			Assert.IsFalse(File.Exists(Path.Combine(Destination.Root.FullName, "heap.hdmp")), "heap dumps are not copied");
			Assert.IsFalse(File.Exists(Path.Combine(Destination.Root.FullName, "locked.txt")), "a file WerFault still holds is skipped, not fatal");
		}

		[TestMethod]
		public void CopyReportFiles_NamesAListedFileWerFaultNeverWrote()
		{
			using TempFolder Report = new TempFolder("Report.wer");
			File.WriteAllText(Path.Combine(Report.Root.FullName, "Report.wer"), "Version=65536\r\nFile[0].Path=WER1.tmp.mdmp\r\nFile[1].Path=memory.hdmp\r\n", Encoding.Unicode);
			using TempFolder Destination = new TempFolder();

			List<string> Copied = WindowsCrashRecords.CopyReportFiles(Report.Root, Destination.Root.FullName, WindowsCrashRecords.MaxCopyBytes, out List<string> Skipped);

			CollectionAssert.AreEquivalent(new[] { "Report.wer" }, Copied.Select(Path.GetFileName).ToList());
			CollectionAssert.AreEquivalent(new[] { "WER1.tmp.mdmp" }, Skipped.Select(Path.GetFileName).ToList(), "the dump the report lists is lost; the heap dump is left out by design");
		}

		[TestMethod]
		public void CopyReportFiles_LeavesAFilePastTheSizeLimitInPlace()
		{
			using TempFolder Report = new TempFolder("Report.wer", "memory.mdmp");
			File.WriteAllBytes(Path.Combine(Report.Root.FullName, "memory.mdmp"), new byte[64]);
			using TempFolder Destination = new TempFolder();

			List<string> Copied = WindowsCrashRecords.CopyReportFiles(Report.Root, Destination.Root.FullName, 32, out List<string> Skipped);

			CollectionAssert.AreEquivalent(new[] { "Report.wer" }, Copied.Select(Path.GetFileName).ToList());
			CollectionAssert.AreEquivalent(new[] { "memory.mdmp" }, Skipped.Select(Path.GetFileName).ToList(), "a file past the limit stays where Windows wrote it and is named as not saved");
			Assert.IsFalse(File.Exists(Path.Combine(Destination.Root.FullName, "memory.mdmp")));
		}

		[TestMethod]
		public void CopyReportFiles_ReturnsNothingForAFolderWindowsMoved()
		{
			using TempFolder Destination = new TempFolder();
			DirectoryInfo Moved = new DirectoryInfo(Path.Combine(Path.GetTempPath(), Path.GetRandomFileName()));

			Assert.AreEqual(0, WindowsCrashRecords.CopyReportFiles(Moved, Destination.Root.FullName, WindowsCrashRecords.MaxCopyBytes, out List<string> Skipped).Count, "the caller finds the report again by its id");
			Assert.AreEqual(0, Skipped.Count, "a moved folder is not a skipped file");
		}

		[TestMethod]
		public void IsReleased_WaitsForEveryFileTheReportLists()
		{
			using TempFolder Report = new TempFolder("Report.wer");
			File.WriteAllText(Path.Combine(Report.Root.FullName, "Report.wer"), "Version=65536\r\nFile[0].Path=WER1.tmp.mdmp\r\nFile[0].Original.Path=\\\\?\\C:\\Temp\\WER1.tmp.mdmp\r\n", Encoding.Unicode);
			Assert.IsFalse(WindowsCrashRecords.IsReleased(Report.Root), "a listed file WerFault has not written yet");

			File.WriteAllText(Path.Combine(Report.Root.FullName, "WER1.tmp.mdmp"), "dump");
			Assert.IsTrue(WindowsCrashRecords.IsReleased(Report.Root));
		}

		[TestMethod]
		public void IsReleased_TakesAnArchivedReportAsItIs()
		{
			using TempFolder Store = new TempFolder();
			DirectoryInfo Report = Directory.CreateDirectory(Path.Combine(Store.Root.FullName, "ReportArchive", "AppCrash_Game.exe_1"));
			File.WriteAllText(Path.Combine(Report.FullName, "Report.wer"), "Version=65536\r\nFile[0].Path=WER1.tmp.mdmp\r\n", Encoding.Unicode);

			Assert.IsTrue(WindowsCrashRecords.IsReleased(Report), "Windows dropped the attachments it sent when it archived the report");
		}

		[TestMethod]
		public void IsReleased_IsFalseWithoutReportWer()
		{
			using TempFolder Report = new TempFolder("memory.mdmp");

			Assert.IsFalse(WindowsCrashRecords.IsReleased(Report.Root), "Report.wer is the report's manifest; the report is not complete without it");
		}

		[TestMethod]
		public void IsReleased_IsFalseWhileWerFaultHoldsAReportFile()
		{
			if (!OperatingSystem.IsWindows())
			{
				Assert.Inconclusive("FileShare.None only locks the file on Windows");
			}

			using TempFolder Report = new TempFolder("Report.wer", "memory.mdmp");
			using (new FileStream(Path.Combine(Report.Root.FullName, "memory.mdmp"), FileMode.Open, FileAccess.ReadWrite, FileShare.None))
			{
				Assert.IsFalse(WindowsCrashRecords.IsReleased(Report.Root), "WerFault is still writing the dump");
			}
			Assert.IsTrue(WindowsCrashRecords.IsReleased(Report.Root));
		}

		[TestMethod]
		[DataRow("-unattended", true, "the flag alone")]
		[DataRow("-log /UNATTENDED -nosplash", true, "slash form, any case")]
		[DataRow("-UnattendedInput", false, "a longer parameter that starts with the flag")]
		[DataRow("-unattended=1", false, "a parameter with a value")]
		[DataRow("-log	-unattended", true, "tab separated, last token")]
		[DataRow("--unattended", false, "double dash")]
		[DataRow("-ExecCmds=\"say -unattended now\" -log", false, "inside a quoted value, which FParse::Param skips")]
		[DataRow("-ExecCmds=\"say -unattended\" -log", false, "inside a quoted value closed right after the token")]
		[DataRow("-ExecCmds=\"say hi\" -unattended", true, "after a closed quote")]
		[DataRow("-Name=Foo\" -unattended", false, "a stray quote puts the rest of the line inside quotes for FParse::Param")]
		[DataRow("-Name=\"Foo\"-unattended", false, "a quote, not whitespace, before the dash")]
		[DataRow("-unattended -unattended", true, "repeated")]
		[DataRow("", false, "no command line")]
		[DataRow(null, false, "null command line")]
		public void HasFlag_MatchesAWholeTokenTheWayTheEngineDoes(string CommandLine, bool bExpected, string Case)
		{
			Assert.AreEqual(bExpected, WindowsAppInstall.HasFlag(CommandLine, "unattended"), Case);
		}

		[TestMethod]
		public void ParseCdbStack_ReturnsTheFramesAfterStackText()
		{
			string Frame1 = "000000ef`8877ad20 00007ff8`71c18cde     : 00000523`3b3cd580 00007722`b1765a01 00007722`b1765a01 00000216`6e3bfc00 : UnrealEditor_Core!LowLevelTasks::Private::FWaitingQueue::PrepareWait+0x89a";
			string Frame2 = "000000ef`8877ad60 00007ff8`71c18d10     : 00000000`00000000 00000000`00000000 00000000`00000000 00000000`00000000 : UnrealEditor_Core!FEvent::Wait+0x40";
			string Output = "FAULTING_IP:\r\nfoo\r\n\r\nSTACK_TEXT:  \r\n" + Frame1 + "\r\n" + Frame2 + "\r\n\r\nFOLLOWUP_IP:\r\nbar\r\n";

			CollectionAssert.AreEqual(
				new[] { "UnrealEditor_Core!LowLevelTasks::Private::FWaitingQueue::PrepareWait+0x89a", "UnrealEditor_Core!FEvent::Wait+0x40" },
				WindowsCrashRecords.ParseCdbStack(Output));
		}

		[TestMethod]
		[DataRow("FAULTING_IP:\r\nfoo\r\nSTACK_TEXT:", "STACK_TEXT ends the output")]
		[DataRow("STACK_TEXT:\r\n\r\nFOLLOWUP_IP:", "empty section")]
		[DataRow("no analysis", "no STACK_TEXT section")]
		[DataRow(null, "no output")]
		public void ParseCdbStack_ReturnsNothingWhenThereAreNoFrames(string AnalysisOutput, string Case)
		{
			Assert.AreEqual(0, WindowsCrashRecords.ParseCdbStack(AnalysisOutput).Count, Case);
		}

		[TestMethod]
		[DataRow(@"C:\Windows\system32\WerFault.exe -u -p 5896 -s 1234", 5896, true, "the -p argument names the process")]
		[DataRow(@"C:\Windows\system32\WerFault.exe -u -p 58960 -s 1234", 5896, false, "a longer pid is another process")]
		[DataRow(@"C:\Windows\system32\WerFault.exe -u -p 589 -s 1234", 5896, false, "a shorter pid is another process")]
		[DataRow(@"C:\Windows\system32\WerFault.exe -pss -s 1234 -p 5896", 5896, true, "the argument order does not matter")]
		[DataRow(@"C:\Windows\system32\WerFault.exe -u -s 5896", 5896, false, "-s is the event handle, not the pid")]
		[DataRow(@"C:\Windows\system32\WerFault.exe -pss -s 1234 -p 5896 -ip 5896", 5896, true, "-ip beside -p changes nothing")]
		[DataRow(@"C:\Windows\system32\WerFault.exe -pss -s 1234 -ip 5896", 5896, false, "the -ip switch alone is not -p")]
		[DataRow(@"C:\Windows\system32\WerFault.exe -u -p", 5896, false, "-p as the last token names nothing")]
		[DataRow(@"C:\Windows\system32\WerFault.exe -u -p 5896x -s 1234", 5896, false, "a pid that is not a number")]
		[DataRow("", 5896, false, "no command line")]
		[DataRow(null, 5896, false, "a process whose command line could not be read")]
		public void WerFaultTargetsProcess_ReadsTheDashPArgument(string CommandLine, int ProcessId, bool bExpected, string Case)
		{
			Assert.AreEqual(bExpected, WindowsCrashRecords.WerFaultTargetsProcess(CommandLine, ProcessId), Case);
		}

		private sealed class TempFolder : IDisposable
		{
			public DirectoryInfo Root { get; }

			public TempFolder(params string[] FileNames)
			{
				Root = Directory.CreateDirectory(Path.Combine(Path.GetTempPath(), "WindowsCrashRecordsTests", Path.GetRandomFileName()));
				foreach (string FileName in FileNames)
				{
					File.WriteAllText(Path.Combine(Root.FullName, FileName), FileName);
				}
			}

			public void Dispose()
			{
				Root.Delete(true);
			}
		}
	}
}
