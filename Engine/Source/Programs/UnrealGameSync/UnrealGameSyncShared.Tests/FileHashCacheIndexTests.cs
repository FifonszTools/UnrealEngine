// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading.Tasks;
using EpicGames.Core;
using UnrealGameSync;
using Xunit;

namespace UnrealGameSync.Tests
{
	/// <summary>
	/// FileHashCache's version 3 file: sorted by digest and indexed by path, searched in place by
	/// <see cref="FileHashCache.OpenForLookup"/>, and still able to read version 1 and 2 files.
	/// </summary>
	public class FileHashCacheIndexTests : IDisposable
	{
		readonly DirectoryReference _rootDir;
		readonly List<FileHashCache> _opened = new List<FileHashCache>();

		public FileHashCacheIndexTests()
		{
			_rootDir = new DirectoryReference(Path.Combine(Path.GetTempPath(), "UGSFileHashCacheIndexTests_" + Guid.NewGuid().ToString("N")));
			DirectoryReference.CreateDirectory(_rootDir);
		}

		public void Dispose()
		{
			foreach (FileHashCache cache in _opened)
			{
				cache.Close();
			}
			try
			{
				DirectoryReference.Delete(_rootDir, true);
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException)
			{
			}
		}

		FileHashCache Open()
		{
			FileHashCache cache = FileHashCache.OpenForLookup(_rootDir);
			_opened.Add(cache);
			return cache;
		}

		static Md5Hash Digest(int value) => Md5Hash.Compute(BitConverter.GetBytes(value));

		FileHashCache MakeSaved(int count)
		{
			FileHashCache cache = FileHashCache.Load(_rootDir);
			for (int idx = 0; idx < count; idx++)
			{
				cache.Update($"Content/Folder{idx % 7}/File{idx}.uasset", Digest(idx), idx + 1, 1000 + idx, new DateTime(2026, 11, 20, 0, 0, 0, DateTimeKind.Utc).AddSeconds(idx));
			}
			cache.Save();
			return cache;
		}

		[Fact]
		public void OpenForLookup_FindsEveryEntry_WithoutLoadingTheFile()
		{
			MakeSaved(5000);

			FileHashCache lookup = Open();
			Assert.True(lookup.IsLookupOnly);
			foreach (int idx in new[] { 0, 1, 2499, 4998, 4999 })
			{
				(FileReference path, long length) = Assert.Single(lookup.GetCandidatesForDigest(Digest(idx)));
				Assert.Equal(FileReference.Combine(_rootDir, $"Content/Folder{idx % 7}/File{idx}.uasset"), path);
				Assert.Equal(1000 + idx, length);
			}
			Assert.Empty(lookup.GetCandidatesForDigest(Digest(5000)));
		}

		[Fact]
		public void OpenForLookup_ReturnsEveryPathSharingADigest()
		{
			FileHashCache cache = FileHashCache.Load(_rootDir);
			Md5Hash shared = Digest(42);
			cache.Update("Plugins/A/Resources/Icon128.uasset", shared, 1, 10, DateTime.UtcNow);
			cache.Update("Plugins/B/Resources/Icon128.uasset", shared, 3, 10, DateTime.UtcNow);
			cache.Update("Plugins/C/Content/Other.uasset", Digest(7), 1, 20, DateTime.UtcNow);
			cache.Save();

			FileHashCache lookup = Open();
			Assert.Equal(new[] { "Plugins/A/Resources/Icon128.uasset", "Plugins/B/Resources/Icon128.uasset" },
				lookup.GetCandidatesForDigest(shared).Select(x => x.Path.MakeRelativeTo(_rootDir).Replace('\\', '/')).OrderBy(x => x, StringComparer.Ordinal));
		}

		[Fact]
		public void Load_ReadsVersion3_BackIntoAnUpdatableCache()
		{
			MakeSaved(300);

			FileHashCache reloaded = FileHashCache.Load(_rootDir);
			Assert.False(reloaded.IsLookupOnly);
			Assert.Single(reloaded.GetCandidatesForDigest(Digest(123)));
			reloaded.Update("Content/New.uasset", Digest(1000), 1, 5, DateTime.UtcNow);
			reloaded.Save();

			FileHashCache lookup = Open();
			Assert.Single(lookup.GetCandidatesForDigest(Digest(1000)));
			Assert.Single(lookup.GetCandidatesForDigest(Digest(123)));
		}

		[Theory]
		[InlineData(1)]
		[InlineData(2)]
		public void AnOlderFile_IsStillRead_AndRewrittenAsVersion3OnSave(int version)
		{
			// Versions 1 and 2: signature, count, then entries in path order; version 2 adds the depot path hash and type
			// modifiers to each entry, as FileHashCacheEntry.Write writes it
			FileReference file = FileHashCache.GetFileReference(_rootDir);
			DirectoryReference.CreateDirectory(file.Directory);
			using (FileStream stream = FileReference.Open(file, FileMode.Create, FileAccess.Write))
			using (BinaryWriter writer = new BinaryWriter(stream, Encoding.UTF8, true))
			{
				writer.Write(((int)'U' << 24) | ((int)'F' << 16) | ((int)'H' << 8) | version);
				writer.Write(2);
				FileHashCacheEntry[] entries =
				{
					new FileHashCacheEntry("Content/Old.uasset", Digest(1), 4, 100, DateTime.UtcNow, 77, 0),
					new FileHashCacheEntry("Content/Older.uasset", Digest(2), 2, 200, DateTime.UtcNow, 78, 0),
				};
				foreach (FileHashCacheEntry entry in entries)
				{
					if (version == 2)
					{
						entry.Write(writer);
					}
					else
					{
						writer.Write(entry.RelativePath);
						writer.Write(entry.Digest.Span);
						writer.Write(entry.Revision);
						writer.Write(entry.Length);
						writer.Write(entry.LastWriteTimeUtc.Ticks);
					}
				}
			}

			// Opened for lookup, an older file is loaded whole as before
			FileHashCache lookup = Open();
			Assert.False(lookup.IsLookupOnly);
			Assert.Single(lookup.GetCandidatesForDigest(Digest(2)));
			Assert.Equal((version == 2) ? 78UL : 0UL, lookup.TryGetEntry("Content/Older.uasset")?.DepotFileHash);

			FileHashCache owner = FileHashCache.Load(_rootDir);
			owner.Update("Content/Newer.uasset", Digest(3), 1, 300, DateTime.UtcNow);
			owner.Save();

			FileHashCache converted = Open();
			Assert.True(converted.IsLookupOnly);
			Assert.Single(converted.GetCandidatesForDigest(Digest(1)));
			Assert.Single(converted.GetCandidatesForDigest(Digest(3)));
			Assert.Equal((version == 2) ? 77UL : 0UL, converted.TryGetEntry("Content/Old.uasset")?.DepotFileHash);
		}

		[Fact]
		public void TryGetEntry_FindsAPathInPlace_WithItsDepotFileAndType()
		{
			FileHashCache cache = FileHashCache.Load(_rootDir);
			for (int idx = 0; idx < 2000; idx++)
			{
				cache.Update($"Content/Folder{idx % 7}/File{idx}.uasset", Digest(idx), idx + 1, 1000 + idx, DateTime.UtcNow, (ulong)(5000 + idx), idx % 3);
			}
			cache.Save();

			FileHashCache lookup = Open();
			Assert.True(lookup.IsLookupOnly);
			foreach (int idx in new[] { 0, 1, 999, 1998, 1999 })
			{
				FileHashCacheEntry? entry = lookup.TryGetEntry($"Content/Folder{idx % 7}/File{idx}.uasset");
				Assert.NotNull(entry);
				Assert.Equal(Digest(idx), entry.Digest);
				Assert.Equal(idx + 1, entry.Revision);
				Assert.Equal(1000 + idx, entry.Length);
				Assert.Equal((ulong)(5000 + idx), entry.DepotFileHash);
				Assert.Equal(idx % 3, entry.TypeModifiers);
			}
			Assert.Null(lookup.TryGetEntry("Content/Folder0/Missing.uasset"));
			if (!ReferenceEquals(FileHashCache.PathComparer, StringComparer.Ordinal))
			{
				// Paths compare the way the platform's file system does
				Assert.Equal(Digest(5), lookup.TryGetEntry("content/folder5/FILE5.uasset")?.Digest);
			}

			lookup.Close();
			Assert.Null(lookup.TryGetEntry("Content/Folder0/File0.uasset"));
		}

		[Fact]
		public void TheOwnerCanSave_WhileASiblingHasItsCacheOpen_AndTheSiblingKeepsItsVersion()
		{
			MakeSaved(10);
			FileHashCache lookup = Open();

			FileHashCache owner = FileHashCache.Load(_rootDir);
			owner.Update("Content/Folder0/File0.uasset", Digest(999), 2, 1, DateTime.UtcNow);
			owner.Save();

			// The save went through (the open lookup didn't block the replace)...
			if (Open() is FileHashCache reopened)
			{
				Assert.Single(reopened.GetCandidatesForDigest(Digest(999)));
			}
			// ...and the open one still answers from the file it opened
			Assert.Single(lookup.GetCandidatesForDigest(Digest(0)));
		}

		[Fact]
		public void ALookupCache_CantBeChanged_AndAfterCloseFindsNothing()
		{
			MakeSaved(3);
			FileHashCache lookup = Open();
			Assert.Throws<InvalidOperationException>(() => lookup.Update("x.uasset", Digest(5), 1, 1, DateTime.UtcNow));
			Assert.Throws<InvalidOperationException>(() => lookup.Save());

			lookup.Close();
			Assert.Empty(lookup.GetCandidatesForDigest(Digest(1)));
			lookup.Close();
		}

		[Fact]
		public void ATruncatedVersion3File_KeepsTheWholeRecordsBeforeTheCut_AndNeverThrows()
		{
			MakeSaved(50);
			FileReference file = FileHashCache.GetFileReference(_rootDir);
			byte[] bytes = FileReference.ReadAllBytes(file);
			long pathsLength = BitConverter.ToInt64(bytes, 8);
			int cut = bytes.Length / 2;
			FileReference.WriteAllBytes(file, bytes.AsSpan(0, cut).ToArray());

			// The records are sorted by digest, so the ones kept are those with the lowest digests, as many as fit whole
			int kept = (int)((cut - 16 - pathsLength) / 64);
			Assert.InRange(kept, 1, 49);
			HashSet<int> expected = Enumerable.Range(0, 50).OrderBy(idx => Digest(idx).Span.ToArray(), Comparer<byte[]>.Create((a, b) => a.AsSpan().SequenceCompareTo(b))).Take(kept).ToHashSet();

			FileHashCache lookup = Open();
			Assert.False(lookup.IsLookupOnly);
			FileHashCache loaded = FileHashCache.Load(_rootDir);
			for (int idx = 0; idx < 50; idx++)
			{
				List<(FileReference Path, long Length)> found = loaded.GetCandidatesForDigest(Digest(idx)).ToList();
				if (expected.Contains(idx))
				{
					(FileReference Path, long Length) entry = Assert.Single(found);
					Assert.Equal(FileReference.Combine(_rootDir, $"Content/Folder{idx % 7}/File{idx}.uasset"), entry.Path);
				}
				else
				{
					Assert.Empty(found);
				}
			}
		}

		[Fact]
		public void ALargeVersion3File_LoadsWhole_AcrossItsReadBlocks()
		{
			// More records than are read at a time, and more path bytes than the path buffer holds, with paths that straddle it
			const int Count = 20000;
			string folder = new string('F', 90);
			FileHashCache cache = FileHashCache.Load(_rootDir);
			for (int idx = 0; idx < Count; idx++)
			{
				cache.Update($"Content/{folder}/File{idx}.uasset", Digest(idx), idx + 1, 1000 + idx, new DateTime(2026, 11, 20, 0, 0, 0, DateTimeKind.Utc));
			}
			cache.Save();

			FileHashCache loaded = FileHashCache.Load(_rootDir);
			Assert.False(loaded.IsLookupOnly);
			for (int idx = 0; idx < Count; idx++)
			{
				(FileReference Path, long Length) entry = Assert.Single(loaded.GetCandidatesForDigest(Digest(idx)));
				Assert.Equal(FileReference.Combine(_rootDir, $"Content/{folder}/File{idx}.uasset"), entry.Path);
			}
		}

		[Fact]
		public void AClosedLookupCache_StillRefusesToBeSaved()
		{
			MakeSaved(3);
			FileHashCache lookup = Open();
			lookup.Close();
			Assert.True(lookup.IsLookupOnly);
			Assert.Throws<InvalidOperationException>(() => lookup.Save());
			Assert.Equal(3, Enumerable.Range(0, 3).Count(idx => FileHashCache.Load(_rootDir).GetCandidatesForDigest(Digest(idx)).Any()));
		}

		[Fact]
		public void PathHashes_MatchForPathsThePathComparerCallsEqual()
		{
			string lower = "Content/\U00010428/caf\u00e9.uasset";
			string upper = "CONTENT/\U00010400/CAF\u00c9.UASSET";
			if (OperatingSystem.IsLinux())
			{
				Assert.NotEqual(FileHashCache.HashPath(lower), FileHashCache.HashPath(upper));
			}
			else
			{
				// Ignoring case pairs up U+10428 and U+10400, which are outside the BMP, as well as the accented letters
				Assert.True(FileHashCache.PathComparer.Equals(lower, upper));
				Assert.Equal(FileHashCache.HashPath(lower), FileHashCache.HashPath(upper));
			}
		}

		[Fact]
		public async Task Lookups_RunOnSeveralThreadsAtOnce_AndFindNothingOnceClosed()
		{
			MakeSaved(2000);
			FileHashCache lookup = Open();
			Parallel.For(0, 2000, new ParallelOptions { MaxDegreeOfParallelism = 8 }, idx => Assert.Single(lookup.GetCandidatesForDigest(Digest(idx))));

			// Closed while 8 threads are searching it: each lookup finds its entry or nothing, and none throws
			Task[] readers = Enumerable.Range(0, 8).Select(_ => Task.Run(() =>
			{
				for (int pass = 0; pass < 5; pass++)
				{
					for (int idx = 0; idx < 2000; idx++)
					{
						Assert.InRange(lookup.GetCandidatesForDigest(Digest(idx)).Count(), 0, 1);
					}
				}
			})).ToArray();
			lookup.Close();
			await Task.WhenAll(readers);
			Assert.Empty(lookup.GetCandidatesForDigest(Digest(1)));
		}
	}
}
