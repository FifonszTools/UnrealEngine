// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using EpicGames.Core;
using EpicGames.Perforce;
using EpicGames.Perforce.Managed;
using Microsoft.Extensions.Logging;
using Microsoft.Extensions.Logging.Abstractions;
using OpenTelemetry.Trace;
using UnrealGameSync;
using Xunit;

namespace UnrealGameSync.Tests
{
	/// <summary>
	/// The cross-branch cache's single-pass verification, adopting files already in place, text files, and keeping hardlinked
	/// peers read-only. Real files under %TEMP%, as in <see cref="CrossBranchFileCacheTests"/>.
	/// </summary>
	public class CrossBranchReuseTests : IDisposable
	{
		readonly DirectoryReference _rootDir;

		public CrossBranchReuseTests()
		{
			_rootDir = new DirectoryReference(Path.Combine(Path.GetTempPath(), "UGSCrossBranchReuseTests_" + Guid.NewGuid().ToString("N")));
			DirectoryReference.CreateDirectory(_rootDir);
		}

		public void Dispose()
		{
			try
			{
				foreach (FileReference file in DirectoryReference.EnumerateFiles(_rootDir, "*", SearchOption.AllDirectories))
				{
					FileReference.SetAttributes(file, FileAttributes.Normal);
				}
				DirectoryReference.Delete(_rootDir, true);
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
			{
			}
		}

		[DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode, EntryPoint = "CreateHardLinkW")]
		static extern bool CreateHardLinkNative(string fileName, string existingFileName, IntPtr securityAttributes);

		FileReference MakeFile(string relativePath, byte[] contents, bool readOnly)
		{
			FileReference file = FileReference.Combine(_rootDir, relativePath);
			DirectoryReference.CreateDirectory(file.Directory);
			FileReference.WriteAllBytes(file, contents);
			if (readOnly)
			{
				FileReference.SetAttributes(file, FileAttributes.ReadOnly);
			}
			return file;
		}

		FileReference MakeLink(string relativePath, FileReference existing)
		{
			FileReference link = FileReference.Combine(_rootDir, relativePath);
			DirectoryReference.CreateDirectory(link.Directory);
			Assert.True(CreateHardLinkNative(link.FullName, existing.FullName, IntPtr.Zero), $"CreateHardLink failed: {Marshal.GetLastWin32Error()}");
			return link;
		}

		static bool IsReadOnly(FileReference file) => FileReference.GetAttributes(file).HasFlag(FileAttributes.ReadOnly);

		static Md5Hash DigestOf(string text) => Md5Hash.Compute(Encoding.UTF8.GetBytes(text));

		static FileType ParseType(string type)
		{
			Assert.True(FileType.TryParse(Encoding.UTF8.GetBytes(type), out FileType fileType));
			return fileType;
		}

		// --- ContentDigest -----------------------------------------------------------------------------------------------

		static bool Matches(string onDisk, string depotForm, bool crlfToLf, int chunkSize)
		{
			byte[] bytes = Encoding.UTF8.GetBytes(onDisk);
			using ContentDigest digest = new ContentDigest(crlfToLf);
			for (int offset = 0; offset < bytes.Length; offset += chunkSize)
			{
				digest.Append(bytes.AsSpan(offset, Math.Min(chunkSize, bytes.Length - offset)));
			}
			return digest.Matches(DigestOf(depotForm));
		}

		[Theory]
		[InlineData(1)]
		[InlineData(2)]
		[InlineData(1024)]
		public void ContentDigest_MatchesCrlfFileAgainstItsLfDigest_WhateverTheChunking(int chunkSize)
		{
			// Chunks of one byte put every CR at the end of a chunk, so the held-back CR is what's tested
			Assert.True(Matches("line one\r\nline two\r\n\r\nlast", "line one\nline two\n\nlast", crlfToLf: true, chunkSize));
		}

		[Fact]
		public void ContentDigest_KeepsCrsThatAreNotPartOfCrlf()
		{
			// A lone CR is written as it is; an embedded CRLF in the depot form is written as CR CRLF
			Assert.True(Matches("a\rb\r\nc\r", "a\rb\nc\r", crlfToLf: true, 3));
			Assert.True(Matches("x\r\r\ny", "x\r\ny", crlfToLf: true, 1));
		}

		[Fact]
		public void ContentDigest_RejectsAFileWithBareLf_EvenWhenTheDigestMatches()
		{
			// An LF-only copy (a sibling with LineEnd unix/share, eg. in Lore mode) has the depot form's own bytes
			Assert.False(Matches("line one\nline two\n", "line one\nline two\n", crlfToLf: true, 1024));
			Assert.False(Matches("mixed\r\nendings\n", "mixed\nendings\n", crlfToLf: true, 1024));
		}

		[Fact]
		public void ContentDigest_IsExact_WithoutLineEndingConversion()
		{
			Assert.True(Matches("a\r\nb\n", "a\r\nb\n", crlfToLf: false, 2));
			Assert.False(Matches("a\r\nb\n", "a\nb\n", crlfToLf: false, 2));
		}

		// --- Types and line endings --------------------------------------------------------------------------------------

		[Fact]
		public void IsEligibleType_TakesBinaryAlways_AndTextOnlyWithAKnownLineEndingAndNoKeywords()
		{
			Assert.True(CrossBranchFileCache.IsEligibleType(ParseType("binary+l"), CrossBranchTextMode.None, out bool crlf) && !crlf);
			Assert.False(CrossBranchFileCache.IsEligibleType(ParseType("text"), CrossBranchTextMode.None, out _));
			Assert.True(CrossBranchFileCache.IsEligibleType(ParseType("text"), CrossBranchTextMode.CrlfOnDisk, out crlf) && crlf);
			Assert.True(CrossBranchFileCache.IsEligibleType(ParseType("text+x"), CrossBranchTextMode.Exact, out crlf) && !crlf);
			Assert.False(CrossBranchFileCache.IsEligibleType(ParseType("text+k"), CrossBranchTextMode.CrlfOnDisk, out _));
			Assert.False(CrossBranchFileCache.IsEligibleType(ParseType("text+ko"), CrossBranchTextMode.CrlfOnDisk, out _));
			Assert.False(CrossBranchFileCache.IsEligibleType(ParseType("utf16"), CrossBranchTextMode.CrlfOnDisk, out _));
		}

		[Fact]
		public void GetTextMode_FollowsTheClientsLineEndings()
		{
			Assert.Equal(CrossBranchTextMode.CrlfOnDisk, CrossBranchFileCache.GetTextMode(ClientLineEndings.Local, isWindows: true));
			Assert.Equal(CrossBranchTextMode.Exact, CrossBranchFileCache.GetTextMode(ClientLineEndings.Local, isWindows: false));
			Assert.Equal(CrossBranchTextMode.CrlfOnDisk, CrossBranchFileCache.GetTextMode(ClientLineEndings.Windows, isWindows: false));
			Assert.Equal(CrossBranchTextMode.Exact, CrossBranchFileCache.GetTextMode(ClientLineEndings.Share, isWindows: true));
			Assert.Equal(CrossBranchTextMode.Exact, CrossBranchFileCache.GetTextMode(ClientLineEndings.Unix, isWindows: true));
			Assert.Equal(CrossBranchTextMode.None, CrossBranchFileCache.GetTextMode(ClientLineEndings.Mac, isWindows: true));
			Assert.Equal(CrossBranchTextMode.None, CrossBranchFileCache.GetTextMode(ClientLineEndings.Unspecified, isWindows: true));
		}

		[Fact]
		public void TryFindCandidate_AcceptsALongerTextFile_OnlyWhenNotExact()
		{
			FileReference sibling = MakeFile("Sibling/Source/Thing.cpp", Encoding.UTF8.GetBytes("a\r\nb\r\n"), readOnly: true);
			Md5Hash digest = DigestOf("a\nb\n");
			FileHashCache cache = FileHashCache.Load(DirectoryReference.Combine(_rootDir, "Sibling"));
			cache.Update("Source/Thing.cpp", digest, 3, 4, DateTime.UtcNow);
			List<FileHashCache> caches = new List<FileHashCache> { cache };

			Assert.Null(CrossBranchFileCache.TryFindCandidate(caches, digest, 4));
			Assert.Equal(sibling, CrossBranchFileCache.TryFindCandidate(caches, digest, 4, exactLength: false));
		}

		[Fact]
		public void TryFindCandidate_RefusesATextFileMoreThanTwiceItsSize()
		{
			// CRLF line endings at most double a file (one of nothing but line ends); anything larger is another file
			FileReference eight = MakeFile("Sibling/Source/Eight.cpp", new byte[8], readOnly: true);
			MakeFile("Other/Source/Nine.cpp", new byte[9], readOnly: true);
			Md5Hash digest = DigestOf("a\nb\n");
			FileHashCache eights = FileHashCache.Load(DirectoryReference.Combine(_rootDir, "Sibling"));
			eights.Update("Source/Eight.cpp", digest, 3, 4, DateTime.UtcNow);
			FileHashCache nines = FileHashCache.Load(DirectoryReference.Combine(_rootDir, "Other"));
			nines.Update("Source/Nine.cpp", digest, 3, 4, DateTime.UtcNow);

			Assert.Equal(eight, CrossBranchFileCache.TryFindCandidate(new List<FileHashCache> { eights }, digest, 4, exactLength: false));
			Assert.Null(CrossBranchFileCache.TryFindCandidate(new List<FileHashCache> { nines }, digest, 4, exactLength: false));
		}

		// --- Folder lookup ------------------------------------------------------------------------------------------------

		[Fact]
		public void GetLookupFolders_TakesOnlyFoldersWithEnoughCandidates()
		{
			List<CrossBranchCandidate> candidates = new List<CrossBranchCandidate>();
			for (int idx = 0; idx < CrossBranchSyncSession.FolderLookupMinCandidates; idx++)
			{
				candidates.Add(new CrossBranchCandidate($"//Stream/Main/Content/Big/File{idx}.uasset", $"Content/Big/File{idx}.uasset", 100, 1));
			}
			candidates.Add(new CrossBranchCandidate("//Stream/Main/Content/Big/Sub/Deeper.uasset", "Content/Big/Sub/Deeper.uasset", 100, 1));
			candidates.Add(new CrossBranchCandidate("//Stream/Main/Content/Small/One.uasset", "Content/Small/One.uasset", 100, 1));

			Assert.Equal(new[] { "//Stream/Main/Content/Big" }, CrossBranchSyncSession.GetLookupFolders(candidates));
			Assert.Equal("//Stream/Main/Content/Big/Sub", CrossBranchSyncSession.GetDepotFolder("//Stream/Main/Content/Big/Sub/Deeper.uasset"));
		}

		// --- Subtree lookup -----------------------------------------------------------------------------------------------

		static List<CrossBranchCandidate> CandidatesUnder(string folder, int count, int perFolder)
		{
			List<CrossBranchCandidate> candidates = new List<CrossBranchCandidate>();
			for (int idx = 0; idx < count; idx++)
			{
				string relative = $"{folder.Substring("//Stream/Main/".Length)}/{idx / perFolder}/File{idx}.uasset";
				candidates.Add(new CrossBranchCandidate($"//Stream/Main/{relative}", relative, 100, 1));
			}
			return candidates;
		}

		[Fact]
		public async Task ChooseSubtreesAsync_TakesDenseSubtreesAndSplitsLargeOnes()
		{
			// One file per folder, as for one-file-per-actor levels: no folder has enough candidates for the folder lookup
			List<CrossBranchCandidate> candidates = new List<CrossBranchCandidate>();
			candidates.AddRange(CandidatesUnder("//Stream/Main/Game/Content/Levels", 6000, 1));
			candidates.AddRange(CandidatesUnder("//Stream/Main/Game/Plugins/Big/Content", 3000, 1));
			candidates.AddRange(CandidatesUnder("//Stream/Main/Game/Plugins/Sparse", 100, 1));
			candidates.AddRange(CandidatesUnder("//Stream/Main/Engine/Few", 10, 1));

			// Files per folder on the server. Game is too large to take whole; Plugins has too few candidates for its files, but
			// one of its plugins is dense; Sparse has candidates but far more files; Engine/Few has too few candidates to ask about.
			Dictionary<string, int> files = new Dictionary<string, int>(StringComparer.Ordinal)
			{
				["//Stream/Main"] = 3_000_000,
				["//Stream/Main/Game"] = 2_000_000,
				["//Stream/Main/Game/Content"] = 8000,
				["//Stream/Main/Game/Plugins"] = 1_900_000,
				["//Stream/Main/Game/Plugins/Big"] = 3500,
				["//Stream/Main/Game/Plugins/Sparse"] = 900_000,
			};
			List<IReadOnlyList<string>> asked = new List<IReadOnlyList<string>>();
			Task<IReadOnlyDictionary<string, int>?> GetFileCounts(IReadOnlyList<string> folders)
			{
				asked.Add(folders.ToList());
				return Task.FromResult<IReadOnlyDictionary<string, int>?>(folders.Where(files.ContainsKey).ToDictionary(x => x, x => files[x], StringComparer.Ordinal));
			}

			List<(string Folder, int Files)> chosen = await CrossBranchSyncSession.ChooseSubtreesAsync(candidates, GetFileCounts);

			Assert.Equal(new[] { ("//Stream/Main/Game/Content", 8000), ("//Stream/Main/Game/Plugins/Big", 3500) }, chosen.OrderBy(x => x.Folder, StringComparer.Ordinal));
			Assert.Equal(new[] { "//Stream/Main" }, asked[0]);
			Assert.DoesNotContain(asked, x => x.Contains("//Stream/Main/Engine/Few"));

			// Every candidate under a chosen subtree is covered; the sparse ones are left to the other lookups
			HashSet<string> subtrees = new HashSet<string>(chosen.Select(x => x.Folder), StringComparer.Ordinal);
			Assert.Equal(9000, candidates.Count(c => CrossBranchSyncSession.IsUnderAny(c.DepotFile, subtrees)));
			Assert.False(CrossBranchSyncSession.IsUnderAny("//Stream/Main/Game/Plugins/Sparse/0/File0.uasset", subtrees));
			Assert.False(CrossBranchSyncSession.IsUnderAny("//Stream/Main/Game/ContentOther/File.uasset", subtrees));
		}

		[Fact]
		public async Task ChooseSubtreesAsync_DoesNothingForSmallSyncsOrWhenCountsFail()
		{
			List<CrossBranchCandidate> few = CandidatesUnder("//Stream/Main/Game/Content", CrossBranchSyncSession.SubtreeLookupMinCandidates - 1, 1);
			bool asked = false;
			Assert.Empty(await CrossBranchSyncSession.ChooseSubtreesAsync(few, _ => { asked = true; return Task.FromResult<IReadOnlyDictionary<string, int>?>(null); }));
			Assert.False(asked);

			List<CrossBranchCandidate> many = CandidatesUnder("//Stream/Main/Game/Content", CrossBranchSyncSession.SubtreeLookupMinCandidates, 1);
			Assert.Empty(await CrossBranchSyncSession.ChooseSubtreesAsync(many, _ => Task.FromResult<IReadOnlyDictionary<string, int>?>(null)));
		}

		// --- Copy ---------------------------------------------------------------------------------------------------------

		[Fact]
		public async Task TryCopyAndVerifyAsync_CopiesACrlfTextFile_AndRejectsAnLfOne()
		{
			Md5Hash digest = DigestOf("one\ntwo\n");
			FileReference crlfSource = MakeFile("Sibling/crlf.txt", Encoding.UTF8.GetBytes("one\r\ntwo\r\n"), readOnly: true);
			FileReference lfSource = MakeFile("Sibling/lf.txt", Encoding.UTF8.GetBytes("one\ntwo\n"), readOnly: true);
			FileReference target = FileReference.Combine(_rootDir, "Target", "out.txt");

			Assert.False(await CrossBranchSyncSession.TryCopyAndVerifyAsync(lfSource, target, digest, crlfToLf: true, null, CancellationToken.None));
			Assert.False(FileReference.Exists(target));
			Assert.False(FileReference.Exists(new FileReference(target.FullName + ".ugstmp")));

			Assert.True(await CrossBranchSyncSession.TryCopyAndVerifyAsync(crlfSource, target, digest, crlfToLf: true, null, CancellationToken.None));
			Assert.Equal("one\r\ntwo\r\n", FileReference.ReadAllText(target));
		}

		[Fact]
		public async Task TryCopyAndVerifyAsync_ReplacingAHardlinkedTarget_LeavesItsPeerReadOnlyAndUnchanged()
		{
			Assert.SkipUnless(OperatingSystem.IsWindows(), "NTFS hardlinks");

			byte[] oldContents = { 1, 1, 1 };
			byte[] newContents = { 2, 2, 2, 2 };
			FileReference peer = MakeFile("Peer/Content/Thing.uasset", oldContents, readOnly: true);
			FileReference target = MakeLink("Target/Content/Thing.uasset", peer);
			FileReference source = MakeFile("Sibling/Content/Thing.uasset", newContents, readOnly: true);

			Assert.True(await CrossBranchSyncSession.TryCopyAndVerifyAsync(source, target, Md5Hash.Compute(newContents), CancellationToken.None));

			Assert.Equal(newContents, FileReference.ReadAllBytes(target));
			Assert.Equal(oldContents, FileReference.ReadAllBytes(peer));
			Assert.True(IsReadOnly(peer), "the peer's file must stay read-only");
			Assert.Equal(1, NativeFileOps.GetLinkCount(peer));
		}

		// --- Adopt --------------------------------------------------------------------------------------------------------

		[Fact]
		public async Task TryAdoptAsync_TakesAReadOnlyFileWithTheRightBytes()
		{
			byte[] contents = Encoding.UTF8.GetBytes("payload");
			FileReference target = MakeFile("Target/a.uasset", contents, readOnly: true);
			DateTime before = FileReference.GetLastWriteTimeUtc(target);

			Assert.True(await CrossBranchSyncSession.TryAdoptAsync(target, Md5Hash.Compute(contents), contents.Length, crlfToLf: false, CancellationToken.None));
			Assert.Equal(before, FileReference.GetLastWriteTimeUtc(target));
			Assert.True(IsReadOnly(target));
		}

		[Fact]
		public async Task TryAdoptAsync_RefusesWritableMismatchedMissingOrWrongSizedFiles()
		{
			byte[] contents = Encoding.UTF8.GetBytes("payload");
			Md5Hash digest = Md5Hash.Compute(contents);

			FileReference writable = MakeFile("Target/writable.uasset", contents, readOnly: false);
			Assert.False(await CrossBranchSyncSession.TryAdoptAsync(writable, digest, contents.Length, false, CancellationToken.None));

			FileReference other = MakeFile("Target/other.uasset", Encoding.UTF8.GetBytes("PAYLOAD"), readOnly: true);
			Assert.False(await CrossBranchSyncSession.TryAdoptAsync(other, digest, contents.Length, false, CancellationToken.None));

			Assert.False(await CrossBranchSyncSession.TryAdoptAsync(FileReference.Combine(_rootDir, "Target", "missing.uasset"), digest, contents.Length, false, CancellationToken.None));

			FileReference same = MakeFile("Target/same.uasset", contents, readOnly: true);
			Assert.False(await CrossBranchSyncSession.TryAdoptAsync(same, digest, contents.Length + 1, false, CancellationToken.None));
		}

		[Fact]
		public async Task TryAdoptAsync_TakesACrlfTextFileByItsLfDigest_ButNotAnLfOne()
		{
			Md5Hash digest = DigestOf("x\ny\n");
			FileReference crlf = MakeFile("Target/crlf.ini", Encoding.UTF8.GetBytes("x\r\ny\r\n"), readOnly: true);
			FileReference lf = MakeFile("Target/lf.ini", Encoding.UTF8.GetBytes("x\ny\n"), readOnly: true);

			Assert.True(await CrossBranchSyncSession.TryAdoptAsync(crlf, digest, 4, crlfToLf: true, CancellationToken.None));
			Assert.False(await CrossBranchSyncSession.TryAdoptAsync(lf, digest, 4, crlfToLf: true, CancellationToken.None));
		}

		// --- NativeFileOps ------------------------------------------------------------------------------------------------

		[Fact]
		public void DeleteKeepingPeersReadOnly_RemovesOneNameOnly()
		{
			Assert.SkipUnless(OperatingSystem.IsWindows(), "NTFS hardlinks");

			FileReference peer = MakeFile("Peer/b.uasset", new byte[] { 7 }, readOnly: true);
			FileReference name = MakeLink("Target/b.uasset", peer);
			Assert.Equal(2, NativeFileOps.GetLinkCount(peer));

			Assert.True(NativeFileOps.DeleteKeepingPeersReadOnly(name));

			Assert.False(FileReference.Exists(name));
			Assert.True(IsReadOnly(peer));
			Assert.Equal(1, NativeFileOps.GetLinkCount(peer));
		}

		[Fact]
		public void ReplaceKeepingPeersReadOnly_MovesIntoAMissingTarget()
		{
			FileReference source = MakeFile("Temp/new.bin", new byte[] { 3 }, readOnly: false);
			FileReference target = FileReference.Combine(_rootDir, "Target", "new.bin");
			DirectoryReference.CreateDirectory(target.Directory);

			Assert.True(NativeFileOps.ReplaceKeepingPeersReadOnly(source, target));
			Assert.False(FileReference.Exists(source));
			Assert.Equal(new byte[] { 3 }, FileReference.ReadAllBytes(target));
		}

		[Fact]
		public void GetFileThreads_DefaultsToHalfTheProcessorsUpTo16()
		{
			int expected = Math.Clamp(Environment.ProcessorCount / 2, 1, CrossBranchFileCache.MaxDefaultFileThreads);
			Assert.Equal(expected, CrossBranchFileCache.GetDefaultFileThreads());
			Assert.Equal(expected, CrossBranchFileCache.GetFileThreads(0));
			Assert.Equal(expected, CrossBranchFileCache.GetFileThreads(-3));
			Assert.Equal(5, CrossBranchFileCache.GetFileThreads(5));
			Assert.Equal(64, CrossBranchFileCache.GetFileThreads(1000));
		}

		[Fact]
		public void PruneMissingOrChanged_OnManyThreadsRemovesExactlyTheStaleEntries()
		{
			FileHashCache cache = FileHashCache.Load(_rootDir);
			List<Md5Hash> kept = new List<Md5Hash>();
			List<Md5Hash> pruned = new List<Md5Hash>();
			for (int idx = 0; idx < 3000; idx++)
			{
				string relativePath = $"Folder{idx % 7}/File{idx}.bin";
				byte[] contents = BitConverter.GetBytes(idx);
				Md5Hash digest = Md5Hash.Compute(contents);
				// A third still match, a third are gone, and a third have changed size
				if (idx % 3 != 1)
				{
					MakeFile(relativePath, (idx % 3 == 0) ? contents : new byte[contents.Length + 1], false);
				}
				cache.Update(relativePath, digest, 1, contents.Length, DateTime.UtcNow);
				(idx % 3 == 0 ? kept : pruned).Add(digest);
			}

			Assert.Equal(pruned.Count, cache.PruneMissingOrChanged(8));
			Assert.Equal(kept.Count, cache.Count);
			Assert.All(kept, digest => Assert.Single(cache.GetCandidatesForDigest(digest)));
			Assert.All(pruned, digest => Assert.Empty(cache.GetCandidatesForDigest(digest)));
		}

		/// <summary>
		/// A connection whose commands wait until <see cref="Release"/> is completed, then return no output, or fail at once
		/// </summary>
		[Fact]
		public async Task KeepAliveAsync_KeepsGoingAfterAnErrorOnAConnectionThatIsStillConnected()
		{
			using StatusConnection connection = new StatusConnection();
			using CancellationTokenSource stop = new CancellationTokenSource();
			Task<bool> keepAlive = CrossBranchFileCache.KeepAliveAsync(connection, TimeSpan.FromMilliseconds(10), TimeSpan.FromMinutes(10), NullLogger.Instance, stop.Token, CancellationToken.None);
			for (int idx = 0; idx < 3; idx++)
			{
				Assert.True(await connection.Entered.WaitAsync(TimeSpan.FromSeconds(10)));
			}
			stop.Cancel();
			Assert.True(await keepAlive.WaitAsync(TimeSpan.FromSeconds(10)));
		}

		[Fact]
		public async Task KeepAliveAsync_ReportsADroppedConnectionUnusable()
		{
			using StatusConnection connection = new StatusConnection { DropOnCommand = true };
			using CancellationTokenSource stop = new CancellationTokenSource();
			Task<bool> keepAlive = CrossBranchFileCache.KeepAliveAsync(connection, TimeSpan.FromMilliseconds(10), TimeSpan.FromMinutes(10), NullLogger.Instance, stop.Token, CancellationToken.None);
			Assert.False(await keepAlive.WaitAsync(TimeSpan.FromSeconds(10)));
			Assert.Equal(1, connection.Commands);
		}

		[Fact]
		public async Task KeepAliveAsync_TakesAnErrorForALostConnectionWhenTheConnectionCantSay()
		{
			using RespondingConnection connection = new RespondingConnection();
			using CancellationTokenSource stop = new CancellationTokenSource();
			Task<bool> keepAlive = CrossBranchFileCache.KeepAliveAsync(connection, TimeSpan.FromMilliseconds(10), TimeSpan.FromMinutes(10), NullLogger.Instance, stop.Token, CancellationToken.None);
			Assert.False(await keepAlive.WaitAsync(TimeSpan.FromSeconds(10)));
			Assert.Equal(1, connection.Commands);
		}

		[Fact]
		public async Task FlagBatchSyncedAsync_TakesNoAnswerForALostConnection()
		{
			using RespondingConnection connection = new RespondingConnection { Silent = true };
			(bool succeeded, bool connectionFailed) = await CrossBranchSyncSession.FlagBatchSyncedAsync(connection, FlagCandidates(2), NullLogger.Instance, CancellationToken.None);
			Assert.False(succeeded);
			Assert.True(connectionFailed);
		}

		[Fact]
		public async Task FlagBatchSyncedAsync_TakesAnErrorOnADroppedConnectionForALostConnection()
		{
			using StatusConnection connection = new StatusConnection { DropOnCommand = true };
			(bool succeeded, bool connectionFailed) = await CrossBranchSyncSession.FlagBatchSyncedAsync(connection, FlagCandidates(1), NullLogger.Instance, CancellationToken.None);
			Assert.False(succeeded);
			Assert.True(connectionFailed);
		}

		[Fact]
		public async Task FlagBatchSyncedAsync_TakesAnErrorOnAConnectionThatIsStillConnectedForAFailedFlag()
		{
			using StatusConnection connection = new StatusConnection();
			(bool succeeded, bool connectionFailed) = await CrossBranchSyncSession.FlagBatchSyncedAsync(connection, FlagCandidates(1), NullLogger.Instance, CancellationToken.None);
			Assert.False(succeeded);
			Assert.False(connectionFailed);
		}

		static List<CrossBranchCandidate> FlagCandidates(int count)
		{
			return Enumerable.Range(0, count).Select(idx => new CrossBranchCandidate($"//Stream/Main/Content/File{idx}.uasset", $"Content/File{idx}.uasset", 100, 1)).ToList();
		}

		/// <summary>
		/// Answers every command with an error from the server, or with nothing at all if <see cref="Silent"/> is set, and can't report
		/// whether the connection was dropped (see <see cref="StatusConnection"/>)
		/// </summary>
		class RespondingConnection : IPerforceConnection
		{
			public int Commands;
			public bool DropOnCommand { get; init; }
			public bool Silent { get; init; }
			public bool Dropped { get; private set; }
			public SemaphoreSlim Entered { get; } = new SemaphoreSlim(0);
			public IPerforceSettings Settings { get; } = new PerforceSettings("localhost:1666", "user") { ClientName = "client" };
			public ILogger Logger => NullLogger.Instance;
			public Tracer Tracer => PerforceConnection.DefaultTracer;

			public IPerforceOutput Command(string command, IReadOnlyList<string> arguments, IReadOnlyList<string>? fileArguments, byte[]? inputData, string? promptResponse, bool interceptIo)
			{
				Interlocked.Increment(ref Commands);
				Dropped |= DropOnCommand;
				Entered.Release();
				return new Output(Silent ? Array.Empty<byte>() : ErrorRecord("Some error from the server."));
			}

			public PerforceRecord CreateRecord(List<KeyValuePair<string, object>> fields) => throw new NotSupportedException();

			public void Dispose()
			{
				Entered.Dispose();
			}

			// A record as p4 -G marshals it: '{', then each key and value, then '0'
			static byte[] ErrorRecord(string message)
			{
				List<byte> bytes = [(byte)'{'];
				AddString(bytes, "code");
				AddString(bytes, "error");
				AddString(bytes, "data");
				AddString(bytes, message);
				AddString(bytes, "severity");
				AddInteger(bytes, (int)PerforceSeverityCode.Failed);
				AddString(bytes, "generic");
				AddInteger(bytes, (int)PerforceGenericCode.Unknown);
				bytes.Add((byte)'0');
				return [.. bytes];
			}

			static void AddString(List<byte> bytes, string text)
			{
				byte[] data = Encoding.UTF8.GetBytes(text);
				bytes.Add((byte)'s');
				bytes.AddRange(BitConverter.GetBytes(data.Length));
				bytes.AddRange(data);
			}

			static void AddInteger(List<byte> bytes, int value)
			{
				bytes.Add((byte)'i');
				bytes.AddRange(BitConverter.GetBytes(value));
			}

			sealed class Output(byte[] data) : IPerforceOutput
			{
				bool _served;

				public ReadOnlyMemory<byte> Data { get; private set; } = data;

				public Task<bool> ReadAsync(CancellationToken token)
				{
					bool hasData = !_served && Data.Length > 0;
					_served = true;
					return Task.FromResult(hasData);
				}

				public void Discard(int numBytes) => Data = Data.Slice(numBytes);

				public ValueTask DisposeAsync() => new ValueTask();
			}
		}

		/// <summary>
		/// A <see cref="RespondingConnection"/> that reports whether it was dropped, as the native client does
		/// </summary>
		sealed class StatusConnection : RespondingConnection, IPerforceConnectionStatus
		{
			public bool IsDropped => Dropped;
		}

		sealed class BlockingConnection : IPerforceConnection
		{
			public int Commands;
			public bool Fail { get; init; }
			public SemaphoreSlim Entered { get; } = new SemaphoreSlim(0);
			public TaskCompletionSource Release { get; } = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
			public IPerforceSettings Settings { get; } = new PerforceSettings("localhost:1666", "user") { ClientName = "client" };
			public ILogger Logger => NullLogger.Instance;
			public Tracer Tracer => PerforceConnection.DefaultTracer;

			public IPerforceOutput Command(string command, IReadOnlyList<string> arguments, IReadOnlyList<string>? fileArguments, byte[]? inputData, string? promptResponse, bool interceptIo)
			{
				Interlocked.Increment(ref Commands);
				Entered.Release();
				if (Fail)
				{
					throw new PerforceException("The connection was closed.");
				}
				return new Output(Release.Task);
			}

			public PerforceRecord CreateRecord(List<KeyValuePair<string, object>> fields) => throw new NotSupportedException();

			public void Dispose()
			{
			}

			sealed class Output(Task release) : IPerforceOutput
			{
				public ReadOnlyMemory<byte> Data => ReadOnlyMemory<byte>.Empty;

				public async Task<bool> ReadAsync(CancellationToken token)
				{
					await release.WaitAsync(token);
					return false;
				}

				public void Discard(int numBytes)
				{
				}

				public ValueTask DisposeAsync() => ValueTask.CompletedTask;
			}
		}

		[Fact]
		public async Task KeepAliveAsync_SendsNothingWhenStoppedBeforeTheFirstInterval()
		{
			using BlockingConnection connection = new BlockingConnection();
			using CancellationTokenSource stop = new CancellationTokenSource();
			Task<bool> keepAlive = CrossBranchFileCache.KeepAliveAsync(connection, TimeSpan.FromMinutes(10), TimeSpan.FromMinutes(10), NullLogger.Instance, stop.Token, CancellationToken.None);
			stop.Cancel();
			Assert.True(await keepAlive.WaitAsync(TimeSpan.FromSeconds(10)));
			Assert.Equal(0, connection.Commands);
		}

		[Fact]
		public async Task KeepAliveAsync_LetsACommandInProgressFinishWhenStopped()
		{
			// Cancelling a command can drop the connection, which is what the keep-alive is there to prevent
			using BlockingConnection connection = new BlockingConnection();
			using CancellationTokenSource stop = new CancellationTokenSource();
			Task<bool> keepAlive = CrossBranchFileCache.KeepAliveAsync(connection, TimeSpan.FromMilliseconds(10), TimeSpan.FromMinutes(10), NullLogger.Instance, stop.Token, CancellationToken.None);
			Assert.True(await connection.Entered.WaitAsync(TimeSpan.FromSeconds(10)));
			stop.Cancel();
			await Task.Delay(200);
			Assert.False(keepAlive.IsCompleted);
			connection.Release.SetResult();
			// The command then ends with no response at all, which the keep-alive takes for a lost connection (see
			// KeepAliveAsync_StopsWithoutThrowingWhenACommandThrows_AndReportsTheConnectionUnusable); it waited for it all the same
			Assert.False(await keepAlive.WaitAsync(TimeSpan.FromSeconds(10)));
			Assert.Equal(1, connection.Commands);
		}

		[Fact]
		public async Task KeepAliveAsync_StopsWithoutThrowingWhenACommandThrows_AndReportsTheConnectionUnusable()
		{
			using BlockingConnection connection = new BlockingConnection { Fail = true };
			using CancellationTokenSource stop = new CancellationTokenSource();
			Task<bool> keepAlive = CrossBranchFileCache.KeepAliveAsync(connection, TimeSpan.FromMilliseconds(10), TimeSpan.FromMinutes(10), NullLogger.Instance, stop.Token, CancellationToken.None);
			Assert.False(await keepAlive.WaitAsync(TimeSpan.FromSeconds(10)));
			Assert.Equal(1, connection.Commands);
		}

		[Fact]
		public async Task KeepAliveAsync_CancelsACommandThatTakesTooLong_AndReportsTheConnectionUnusable()
		{
			using BlockingConnection connection = new BlockingConnection();
			using CancellationTokenSource stop = new CancellationTokenSource();
			Task<bool> keepAlive = CrossBranchFileCache.KeepAliveAsync(connection, TimeSpan.FromMilliseconds(10), TimeSpan.FromMilliseconds(200), NullLogger.Instance, stop.Token, CancellationToken.None);
			Assert.False(await keepAlive.WaitAsync(TimeSpan.FromSeconds(10)));
			Assert.Equal(1, connection.Commands);
		}

		[Fact]
		public void PruneMissingOrChanged_DoesNothingOnAnEmptyCache()
		{
			FileHashCache cache = FileHashCache.Load(_rootDir);
			Assert.Equal(0, cache.PruneMissingOrChanged(4, null));
		}

		[Fact]
		public void IsEligibleType_RefusesModtimeFiles()
		{
			Assert.False(CrossBranchFileCache.IsEligibleType(ParseType("binary+m"), CrossBranchTextMode.None, out _));
			Assert.False(CrossBranchFileCache.IsEligibleType(ParseType("binary+lm"), CrossBranchTextMode.None, out _));
			Assert.False(CrossBranchFileCache.IsEligibleType(ParseType("text+m"), CrossBranchTextMode.CrlfOnDisk, out _));
			Assert.True(CrossBranchFileCache.IsEligibleType(ParseType("binary+l"), CrossBranchTextMode.None, out _));
		}

		[Fact]
		public void IsFailedResponse_IgnoresWarnings()
		{
			Assert.False(CrossBranchFileCache.IsFailedResponse(null));
			Assert.False(CrossBranchFileCache.IsFailedResponse(PerforceSeverityCode.Warning));
			Assert.True(CrossBranchFileCache.IsFailedResponse(PerforceSeverityCode.Failed));
			Assert.True(CrossBranchFileCache.IsFailedResponse(PerforceSeverityCode.Fatal));
		}

		[Fact]
		public void PruneMissingOrChanged_KeepsATextFileLongerOnDiskThanRecorded()
		{
			// A text file is recorded with the depot's size (LF), and CRLF line endings make it longer on disk
			FileHashCache cache = FileHashCache.Load(_rootDir);
			byte[] lf = Encoding.ASCII.GetBytes("one\ntwo\n");
			byte[] crlf = Encoding.ASCII.GetBytes("one\r\ntwo\r\n");
			MakeFile("Text/Longer.txt", crlf, true);
			MakeFile("Text/Shorter.txt", Encoding.ASCII.GetBytes("one"), true);
			MakeFile("Binary/Longer.bin", crlf, true);
			cache.Update("Text/Longer.txt", Md5Hash.Compute(lf), 1, lf.Length, DateTime.UtcNow);
			cache.Update("Text/Shorter.txt", Md5Hash.Compute(lf), 1, lf.Length, DateTime.UtcNow);
			cache.Update("Text/Missing.txt", Md5Hash.Compute(lf), 1, lf.Length, DateTime.UtcNow);
			cache.Update("Binary/Longer.bin", Md5Hash.Compute(lf), 1, lf.Length, DateTime.UtcNow);

			Assert.Equal(3, cache.PruneMissingOrChanged(4, entry => entry.RelativePath.StartsWith("Text/", StringComparison.Ordinal)));
			Assert.NotNull(cache.TryGetEntry("Text/Longer.txt"));
			Assert.Null(cache.TryGetEntry("Text/Shorter.txt"));
			Assert.Null(cache.TryGetEntry("Text/Missing.txt"));
			Assert.Null(cache.TryGetEntry("Binary/Longer.bin"));
		}

		[Fact]
		public void RecordedModifiers_MarkTextRevisionsOnly()
		{
			FileTypeModifiers text = CrossBranchFileCache.GetRecordedModifiers(new FileType(FileTypeBase.Text, FileTypeModifiers.AlwaysWritable));
			FileTypeModifiers binary = CrossBranchFileCache.GetRecordedModifiers(new FileType(FileTypeBase.Binary, FileTypeModifiers.AlwaysWritable));
			Assert.True(CrossBranchFileCache.IsTextRevision((int)text));
			Assert.True(text.HasFlag(FileTypeModifiers.AlwaysWritable));
			Assert.False(CrossBranchFileCache.IsTextRevision((int)binary));
			Assert.Equal(FileTypeModifiers.AlwaysWritable, binary);
			// Unknown modifiers (-1) set every bit, and say nothing about the type
			Assert.False(CrossBranchFileCache.IsTextRevision(-1));
			// Negative, which UGS builds from before the marker take for unknown, and leave out of their sibling-revision lookup
			Assert.True((int)text < 0);
			Assert.True((int)CrossBranchFileCache.GetRecordedModifiers(new FileType(FileTypeBase.Text, default)) < 0);
		}
	}
}
