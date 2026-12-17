// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using Microsoft.VisualStudio.TestTools.UnitTesting;
using UnrealBuildTool;

namespace Gauntlet.Tests.LaunchOn
{
	/// <summary>
	/// LaunchOnDoneFile: one file per session, PASS or FAIL on its first line, the reason after a FAIL
	/// </summary>
	[TestClass]
	public sealed class LaunchOnDoneFileTests
	{
		string TempDir = null!;

		[TestInitialize]
		public void Setup()
		{
			TempDir = Path.Combine(Path.GetTempPath(), "LaunchOnDoneFileTests", Guid.NewGuid().ToString("N"));
		}

		[TestCleanup]
		public void Cleanup()
		{
			if (Directory.Exists(TempDir))
			{
				Directory.Delete(TempDir, true);
			}
		}

		private string NewPath()
		{
			return LaunchOnDoneFile.GetPath(TempDir, Guid.NewGuid().ToString());
		}

		[TestMethod]
		public void GetPath_IsPerSession()
		{
			Assert.AreEqual(Path.Combine(TempDir, "LaunchOn", "S1", "client.done"), LaunchOnDoneFile.GetPath(TempDir, "S1"));
			Assert.AreNotEqual(LaunchOnDoneFile.GetPath(TempDir, "S1"), LaunchOnDoneFile.GetPath(TempDir, "S2"));
		}

		[TestMethod]
		public void GetPath_RejectsSessionIdThatIsNotOneFolderName()
		{
			foreach (string Bad in new[] { "", " ", "..", "a/b", "a\\b" })
			{
				Assert.ThrowsExactly<ArgumentException>(() => LaunchOnDoneFile.GetPath(TempDir, Bad), "SessionId: '" + Bad + "'");
			}
		}

		[TestMethod]
		public void WritePass_ReadsBackPass()
		{
			string FilePath = NewPath();
			LaunchOnDoneFile.Write(FilePath, LaunchOnClientVerdict.Pass, "");
			Assert.IsTrue(LaunchOnDoneFile.TryRead(FilePath, out LaunchOnClientVerdict Verdict, out string Reason));
			Assert.AreEqual(LaunchOnClientVerdict.Pass, Verdict);
			Assert.AreEqual("", Reason);
			// The editor test reads the first line
			Assert.AreEqual("PASS", File.ReadAllLines(FilePath)[0]);
		}

		[TestMethod]
		public void WriteFail_ReadsBackFailAndReason()
		{
			string FilePath = NewPath();
			string Why = "Expected map not loaded\nlast line: LogLoad: Took 1s";
			LaunchOnDoneFile.Write(FilePath, LaunchOnClientVerdict.Fail, Why);
			Assert.IsTrue(LaunchOnDoneFile.TryRead(FilePath, out LaunchOnClientVerdict Verdict, out string Reason));
			Assert.AreEqual(LaunchOnClientVerdict.Fail, Verdict);
			Assert.AreEqual(Why, Reason.Replace("\r\n", "\n"));
			Assert.AreEqual("FAIL", File.ReadAllLines(FilePath)[0]);
		}

		[TestMethod]
		public void WriteFail_WithoutReason_Throws()
		{
			// The reason is what the editor test reports; a FAIL without one hides the cause
			Assert.ThrowsExactly<ArgumentException>(() => LaunchOnDoneFile.Write(NewPath(), LaunchOnClientVerdict.Fail, " "));
		}

		[TestMethod]
		public void Write_ReplacesEarlierVerdictAndLeavesNoOtherFile()
		{
			string FilePath = NewPath();
			LaunchOnDoneFile.Write(FilePath, LaunchOnClientVerdict.Fail, "first");
			LaunchOnDoneFile.Write(FilePath, LaunchOnClientVerdict.Pass, "");
			Assert.IsTrue(LaunchOnDoneFile.TryRead(FilePath, out LaunchOnClientVerdict Verdict, out _));
			Assert.AreEqual(LaunchOnClientVerdict.Pass, Verdict);
			CollectionAssert.AreEqual(new[] { FilePath }, Directory.GetFiles(Path.GetDirectoryName(FilePath)!));
		}

		[TestMethod]
		public void TryWrite_Writable_WritesTheVerdict()
		{
			string FilePath = NewPath();
			Assert.IsTrue(LaunchOnDoneFile.TryWrite(FilePath, LaunchOnClientVerdict.Fail, "why", out string Error), Error);
			Assert.AreEqual("", Error);
			Assert.IsTrue(LaunchOnDoneFile.TryRead(FilePath, out LaunchOnClientVerdict Verdict, out string Reason));
			Assert.AreEqual(LaunchOnClientVerdict.Fail, Verdict);
			Assert.AreEqual("why", Reason);
		}

		[TestMethod]
		public void TryWrite_FolderCantBeCreated_FalseWithTheErrorInsteadOfThrowing()
		{
			// A file where the session folder should be: the IO error must reach the test's result, not escape its teardown
			string FilePath = NewPath();
			string SessionFolder = Path.GetDirectoryName(FilePath)!;
			Directory.CreateDirectory(Path.GetDirectoryName(SessionFolder)!);
			File.WriteAllText(SessionFolder, "not a folder");

			Assert.IsFalse(LaunchOnDoneFile.TryWrite(FilePath, LaunchOnClientVerdict.Fail, "why", out string Error));
			StringAssert.Contains(Error, FilePath);
		}

		[TestMethod]
		public void TryRead_NoFile_ReturnsFalse()
		{
			Assert.IsFalse(LaunchOnDoneFile.TryRead(NewPath(), out _, out _));
		}

		[TestMethod]
		public void Delete_RemovesFileAndIgnoresMissingOne()
		{
			string FilePath = NewPath();
			LaunchOnDoneFile.Write(FilePath, LaunchOnClientVerdict.Pass, "");
			LaunchOnDoneFile.Delete(FilePath);
			Assert.IsFalse(File.Exists(FilePath));
			LaunchOnDoneFile.Delete(FilePath);
		}

		[TestMethod]
		public void TryRead_UnexpectedContent_Throws()
		{
			string FilePath = NewPath();
			Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
			foreach (string Content in new[] { "", "MAYBE", "pass ok" })
			{
				File.WriteAllText(FilePath, Content);
				Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnDoneFile.TryRead(FilePath, out _, out _), "Content: '" + Content + "'");
			}
		}

		/// <summary>A made-up raw device id in the form adb uses for a network device: the ':' must survive</summary>
		private const string RawDeviceId = "fake-serial:5555";

		[TestMethod]
		public void HandOff_GetPath_IsPerSessionNextToTheDoneFile()
		{
			string HandOff = LaunchOnDeviceHandOff.GetPath(TempDir, "S1");
			Assert.AreEqual(Path.Combine(TempDir, "LaunchOn", "S1", "reserved-device.id"), HandOff);
			Assert.AreEqual(Path.GetDirectoryName(LaunchOnDoneFile.GetPath(TempDir, "S1")), Path.GetDirectoryName(HandOff));
			Assert.AreNotEqual(HandOff, LaunchOnDeviceHandOff.GetPath(TempDir, "S2"));
		}

		[TestMethod]
		public void HandOff_GetPath_RejectsAnythingButOneFolderName()
		{
			foreach (string SessionId in new[] { "", " ", ".", "..", "a/b", "a\\b" })
			{
				Assert.ThrowsExactly<ArgumentException>(() => LaunchOnDeviceHandOff.GetPath(TempDir, SessionId), "Session id: '" + SessionId + "'");
			}
		}

		[TestMethod]
		public void HandOff_TryWrite_WritesTheRawIdVerbatimAndWhole()
		{
			string FilePath = LaunchOnDeviceHandOff.GetPath(TempDir, "S1");
			Assert.IsTrue(LaunchOnDeviceHandOff.TryWrite(FilePath, "old-id", out _));
			Assert.IsTrue(LaunchOnDeviceHandOff.TryWrite(FilePath, RawDeviceId, out string Error), Error);
			Assert.AreEqual(RawDeviceId, File.ReadAllText(FilePath), "The id is written alone, unchanged, replacing an earlier one");
			Assert.IsFalse(File.Exists(FilePath + ".tmp"), "The file is moved into place whole");
		}

		[TestMethod]
		public void HandOff_TryWrite_EmptyId_Throws()
		{
			string FilePath = LaunchOnDeviceHandOff.GetPath(TempDir, "S1");
			Assert.ThrowsExactly<ArgumentException>(() => LaunchOnDeviceHandOff.TryWrite(FilePath, " ", out _));
			Assert.IsFalse(File.Exists(FilePath));
		}

		[TestMethod]
		public void HandOff_TryWrite_FileSystemError_IsReturnedWithoutTheId()
		{
			// The session folder is taken by a file, so the hand-off can't be written
			string FilePath = LaunchOnDeviceHandOff.GetPath(TempDir, "S1");
			Directory.CreateDirectory(Path.GetDirectoryName(Path.GetDirectoryName(FilePath))!);
			File.WriteAllText(Path.GetDirectoryName(FilePath)!, "");

			Assert.IsFalse(LaunchOnDeviceHandOff.TryWrite(FilePath, RawDeviceId, out string Error));
			Assert.IsFalse(string.IsNullOrWhiteSpace(Error));
			Assert.IsFalse(Error.Contains(RawDeviceId), "The device id must never reach a log or report: " + Error);
		}

		[TestMethod]
		public void HandOff_Delete_MissingFileIsFine()
		{
			string FilePath = LaunchOnDeviceHandOff.GetPath(TempDir, "S1");
			LaunchOnDeviceHandOff.Delete(FilePath);
			Assert.IsTrue(LaunchOnDeviceHandOff.TryWrite(FilePath, RawDeviceId, out _));
			LaunchOnDeviceHandOff.Delete(FilePath);
			Assert.IsFalse(File.Exists(FilePath));
		}

		private sealed class FakeDeviceIds : ILaunchOnDeviceIdSource
		{
			private readonly UnrealTargetPlatform Platform;

			public FakeDeviceIds(UnrealTargetPlatform InPlatform)
			{
				Platform = InPlatform;
			}

			public bool CanSupportPlatform(UnrealTargetPlatform InPlatform) => InPlatform == Platform;

			public string ReadDeviceId(ITargetDevice Device) => RawDeviceId;
		}

		private sealed class OtherFakeDeviceIds : ILaunchOnDeviceIdSource
		{
			public bool CanSupportPlatform(UnrealTargetPlatform InPlatform) => InPlatform == UnrealTargetPlatform.Android;

			public string ReadDeviceId(ITargetDevice Device) => "";
		}

		[TestMethod]
		public void NoDeviceId_FailsClosed()
		{
			// A platform with no id source can't hand the editor a guessed id (such as the device's display name)
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => NoLaunchOnDeviceId.Instance.ReadDeviceId(null!));
			StringAssert.Contains(Ex.Message, "device id");
		}

		[TestMethod]
		public void SelectDeviceId_PicksTheOneSupportingSourceElseTheDefault()
		{
			FakeDeviceIds Android = new FakeDeviceIds(UnrealTargetPlatform.Android);
			ILaunchOnDeviceIdSource[] Candidates = { new FakeDeviceIds(UnrealTargetPlatform.Win64), Android };
			Assert.AreSame(Android, LaunchOnDeviceIdSources.Select(Candidates, UnrealTargetPlatform.Android));
			Assert.AreSame(NoLaunchOnDeviceId.Instance, LaunchOnDeviceIdSources.Select(Candidates, UnrealTargetPlatform.Linux));
			Assert.AreSame(NoLaunchOnDeviceId.Instance, LaunchOnDeviceIdSources.Select(null!, UnrealTargetPlatform.Android));
		}

		[TestMethod]
		public void SelectDeviceId_TwoSupportingSources_ThrowsNamingBoth()
		{
			ILaunchOnDeviceIdSource[] Candidates = { new FakeDeviceIds(UnrealTargetPlatform.Android), new OtherFakeDeviceIds() };
			LaunchOnException Ex = Assert.ThrowsExactly<LaunchOnException>(() => LaunchOnDeviceIdSources.Select(Candidates, UnrealTargetPlatform.Android));
			StringAssert.Contains(Ex.Message, nameof(FakeDeviceIds));
			StringAssert.Contains(Ex.Message, nameof(OtherFakeDeviceIds));
		}

		[TestMethod]
		public void FindAllDeviceIds_LeavesOutTheDefault()
		{
			Assert.IsFalse(LaunchOnDeviceIdSources.FindAll().Any(Source => Source is NoLaunchOnDeviceId));
		}
	}
}
