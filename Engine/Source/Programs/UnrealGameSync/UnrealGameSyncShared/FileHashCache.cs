// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Buffers.Binary;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading.Tasks;
using EpicGames.Core;

namespace UnrealGameSync
{
	/// <summary>
	/// A single file's recorded digest, as of the last time this workspace synced it.
	/// </summary>
	public class FileHashCacheEntry
	{
		public string RelativePath { get; }
		public Md5Hash Digest { get; }
		public int Revision { get; }
		public long Length { get; }
		public DateTime LastWriteTimeUtc { get; }

		/// <summary>
		/// Hash of the Perforce server and depot path the digest was recorded for (see <see cref="FileHashCache.HashDepotFile"/>), or 0 if unknown
		/// </summary>
		public ulong DepotFileHash { get; }

		/// <summary>
		/// The Perforce type modifiers of <see cref="Revision"/> (a FileTypeModifiers value, with the top bit set for a text revision, see
		/// CrossBranchFileCache.TextRevision), or -1 if unknown
		/// </summary>
		public int TypeModifiers { get; }

		public FileHashCacheEntry(string relativePath, Md5Hash digest, int revision, long length, DateTime lastWriteTimeUtc, ulong depotFileHash = 0, int typeModifiers = -1)
		{
			RelativePath = relativePath;
			Digest = digest;
			Revision = revision;
			Length = length;
			LastWriteTimeUtc = lastWriteTimeUtc;
			DepotFileHash = depotFileHash;
			TypeModifiers = typeModifiers;
		}

		internal FileHashCacheEntry(BinaryReader reader, bool hasDepotInfo)
		{
			RelativePath = ReadBoundedString(reader);
			Digest = new Md5Hash(reader.ReadBytes(Md5Hash.NumBytes));
			Revision = reader.ReadInt32();
			Length = reader.ReadInt64();
			LastWriteTimeUtc = new DateTime(reader.ReadInt64(), DateTimeKind.Utc);
			DepotFileHash = hasDepotInfo ? reader.ReadUInt64() : 0;
			TypeModifiers = hasDepotInfo ? reader.ReadInt32() : -1;
		}

		internal void Write(BinaryWriter writer)
		{
			writer.Write(RelativePath);
			writer.Write(Digest.Span);
			writer.Write(Revision);
			writer.Write(Length);
			writer.Write(LastWriteTimeUtc.Ticks);
			writer.Write(DepotFileHash);
			writer.Write(TypeModifiers);
		}

		// Generous even for an extended-length Windows path (up to 32,767 UTF-16 chars, ~128KB
		// worst-case as UTF8) while still bounding a corrupt length prefix to a trivial allocation.
		const int MaxRelativePathBytes = 131072;

		/// <summary>
		/// Reads a string the same way <see cref="BinaryReader.ReadString"/> does (a 7-bit-encoded
		/// byte-length prefix followed by UTF8 bytes), except the length is sanity-checked BEFORE
		/// allocating a buffer for it -- ReadString allocates first and validates never, so a corrupt
		/// length prefix (bit rot, a torn write -- the exact scenario this class explicitly promises
		/// to survive) can declare a string up to int.MaxValue bytes long and throw
		/// OutOfMemoryException, which Load()'s best-effort catch list has no safe way to handle
		/// (OutOfMemoryException is not reliably recoverable at the point it's thrown).
		/// </summary>
		static string ReadBoundedString(BinaryReader reader)
		{
			int length = 0;
			int shift = 0;
			byte b;
			do
			{
				if (shift >= 5 * 7)
				{
					throw new FormatException("Invalid 7-bit encoded length prefix.");
				}
				b = reader.ReadByte();
				length |= (b & 0x7F) << shift;
				shift += 7;
			}
			while ((b & 0x80) != 0);

			if (length < 0 || length > MaxRelativePathBytes)
			{
				throw new FormatException($"Cache entry path length {length} exceeds the sanity limit of {MaxRelativePathBytes} bytes.");
			}

			byte[] bytes = reader.ReadBytes(length);
			return Encoding.UTF8.GetString(bytes);
		}
	}

	/// <summary>
	/// Per-workspace cache of MD5 digests for previously synced files, persisted at
	/// &lt;RootDir&gt;/.ugs/filehashes.bin. This lets a sibling branch enlistment on the same
	/// machine reuse an already-downloaded, byte-identical revision instead of re-fetching it
	/// from the Perforce server. A workspace only ever writes its own cache file; other
	/// workspaces only read it, so there's no shared mutable state or cross-process locking.
	/// </summary>
	public class FileHashCache
	{
		// Version 2 adds the depot path hash and type modifiers to each entry
		const int SignatureV1 = ((int)'U' << 24) | ((int)'F' << 16) | ((int)'H' << 8) | 1;
		const int Signature = ((int)'U' << 24) | ((int)'F' << 16) | ((int)'H' << 8) | 2;

		// Ordinal (case-sensitive) on Linux, where two relative paths differing only by casing can
		// legitimately be distinct files on a case-sensitive filesystem (ext4 etc.) -- treating them
		// as the same key would silently evict one entry. OrdinalIgnoreCase elsewhere matches the
		// default case-insensitive behavior of Windows (NTFS) and macOS (APFS, in its default mode).
		// APFS can also be formatted case-sensitive, in which case this same failure mode applies on
		// macOS too -- not detected here, since that would need an actual filesystem probe rather than
		// just a platform check. Impact stays bounded either way: every copy is digest-verified before
		// use, so a case collision here can only lose a reuse opportunity, never corrupt anything.
		/// <summary>
		/// The comparer to use for workspace-relative paths on this platform. Exposed so other
		/// callers keying on the same kind of relative path (e.g. WorkspaceUpdate's set of paths
		/// resolved via the cross-branch cache) use consistent case-sensitivity semantics rather than
		/// each picking their own.
		/// </summary>
		public static readonly StringComparer PathComparer = RuntimeInformation.IsOSPlatform(OSPlatform.Linux) ? StringComparer.Ordinal : StringComparer.OrdinalIgnoreCase;

		readonly Dictionary<string, FileHashCacheEntry> _entriesByPath = new Dictionary<string, FileHashCacheEntry>(PathComparer);
		readonly Dictionary<Md5Hash, List<FileHashCacheEntry>> _entriesByDigest = new Dictionary<Md5Hash, List<FileHashCacheEntry>>();

		bool _dirty;

		/// <summary>
		/// Root directory of the workspace this cache belongs to. Relative paths recorded in
		/// the cache are relative to this directory (the same convention as PerforceUtils.GetClientRelativePath).
		/// </summary>
		public DirectoryReference RootDir { get; }

		/// <summary>
		/// Location of the persisted cache file
		/// </summary>
		public FileReference File { get; }

		private FileHashCache(DirectoryReference rootDir, FileReference file)
		{
			RootDir = rootDir;
			File = file;
		}

		/// <summary>
		/// Gets the location of the cache file for a given workspace root, without loading it.
		/// </summary>
		public static FileReference GetFileReference(DirectoryReference rootDir)
		{
			return FileReference.Combine(UserSettings.GetConfigDir(rootDir), "filehashes.bin");
		}

		/// <summary>
		/// Loads the cache for a workspace. A missing or corrupt cache file is treated as empty;
		/// it will be rebuilt as the workspace syncs.
		/// </summary>
		public static FileHashCache Load(DirectoryReference rootDir)
		{
			FileHashCache cache = new FileHashCache(rootDir, GetFileReference(rootDir));
			if (FileReference.Exists(cache.File))
			{
				try
				{
					// FileShare.Delete lets the owning workspace's Save() replace this file (via a
					// temp-file rename) while a sibling workspace has it open here for reading --
					// without it, the owner's rename would fail with an access-denied error whenever
					// a sibling happened to be reading its cache at the same moment.
					using FileStream stream = FileReference.Open(cache.File, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
					using BinaryReader reader = new BinaryReader(stream, Encoding.UTF8, true);
					int signature = reader.ReadInt32();
					if (signature == Signature || signature == SignatureV1)
					{
						int count = reader.ReadInt32();
						for (int idx = 0; idx < count; idx++)
						{
							cache.AddInternal(new FileHashCacheEntry(reader, signature == Signature));
						}
					}
				}
				catch (IOException)
				{
				}
				catch (ArgumentException)
				{
					// A truncated entry can leave fewer than Md5Hash.NumBytes remaining, which the
					// Md5Hash constructor rejects. This is a best-effort cache: a corrupt file must
					// never fail a sync -- entries read before the corruption point are kept; Save()
					// will overwrite the file with a clean copy once this workspace next records
					// something.
				}
				catch (FormatException)
				{
					// In-place corruption (disk error, bit rot, a torn write) landing on a string's
					// 7-bit-encoded length prefix throws this instead of the IOException a plain EOF
					// would raise, or the ArgumentException a short Md5Hash read would raise. Same
					// best-effort handling as above.
				}
				catch (UnauthorizedAccessException)
				{
					// FileReference.Exists is a metadata check and doesn't guarantee the read-data ACL
					// check Open performs will succeed -- realistic for this feature's whole premise of
					// multiple enlistments on one shared machine (a cache file copied from another
					// user's profile with preserved ACLs, restrictive AV/enterprise tooling, etc.).
					// Same best-effort handling as above: this must not abort the sync that's loading it.
				}
			}
			return cache;
		}

		void AddInternal(FileHashCacheEntry entry)
		{
			_entriesByPath[entry.RelativePath] = entry;
			AddToDigestIndex(entry);
		}

		void AddToDigestIndex(FileHashCacheEntry entry)
		{
			if (!_entriesByDigest.TryGetValue(entry.Digest, out List<FileHashCacheEntry>? list))
			{
				list = new List<FileHashCacheEntry>();
				_entriesByDigest.Add(entry.Digest, list);
			}
			list.Add(entry);
		}

		void RemoveFromDigestIndex(FileHashCacheEntry entry)
		{
			if (_entriesByDigest.TryGetValue(entry.Digest, out List<FileHashCacheEntry>? list))
			{
				list.Remove(entry);
				if (list.Count == 0)
				{
					// Otherwise this dictionary only ever grows for the lifetime of the process: every
					// digest change (Update() on an existing path) or prune leaves a dead empty list
					// behind, and the GUI process can run for weeks as a tray app.
					_entriesByDigest.Remove(entry.Digest);
				}
			}
		}

		/// <summary>
		/// Records (or updates) the digest for a synced file. Call <see cref="Save"/> once after
		/// a sync completes to persist the accumulated updates.
		/// </summary>
		public void Update(string relativePath, Md5Hash digest, int revision, long length, DateTime lastWriteTimeUtc, ulong depotFileHash = 0, int typeModifiers = -1)
		{
			if (_entriesByPath.TryGetValue(relativePath, out FileHashCacheEntry? existing))
			{
				RemoveFromDigestIndex(existing);
			}

			FileHashCacheEntry entry = new FileHashCacheEntry(relativePath, digest, revision, length, lastWriteTimeUtc, depotFileHash, typeModifiers);
			_entriesByPath[relativePath] = entry;
			AddToDigestIndex(entry);
			_dirty = true;
		}

		/// <summary>
		/// Finds the entry recorded for a workspace-relative path, if any
		/// </summary>
		/// <param name="relativePath">Path of the file, relative to <see cref="RootDir"/></param>
		/// <returns>The entry, or null if there is none</returns>
		public FileHashCacheEntry? TryGetEntry(string relativePath)
		{
			_entriesByPath.TryGetValue(relativePath, out FileHashCacheEntry? entry);
			return entry;
		}

		/// <summary>
		/// Hashes a depot path, with the server it is on, for <see cref="FileHashCacheEntry.DepotFileHash"/>. The same
		/// depot path and revision on another server can be a different file. Stable across runs, and never 0.
		/// </summary>
		/// <param name="serverId">Identity of the Perforce server</param>
		/// <param name="depotFile">Depot path of the file</param>
		/// <returns>The hash</returns>
		public static ulong HashDepotFile(string serverId, string depotFile)
		{
			ulong hash = BinaryPrimitives.ReadUInt64LittleEndian(Md5Hash.Compute(Encoding.UTF8.GetBytes($"{serverId}\n{depotFile}")).Span);
			return (hash == 0) ? 1 : hash;
		}

		/// <summary>
		/// Finds candidate files in this workspace matching the given digest. Callers must still
		/// verify the file exists on disk with the expected length, and re-hash it after copying,
		/// before trusting its contents — this cache only records what this workspace last knew.
		/// </summary>
		public IEnumerable<(FileReference Path, long Length)> GetCandidatesForDigest(Md5Hash digest)
		{
			if (_entriesByDigest.TryGetValue(digest, out List<FileHashCacheEntry>? list))
			{
				foreach (FileHashCacheEntry entry in list)
				{
					// Load() only guards its own parsing, not later use: in-place corruption (bit rot,
					// a disk error) landing on a path character doesn't shift the record framing, so a
					// corrupted-but-still-string-shaped RelativePath (e.g. containing a null character)
					// parses out of Load() without error, and only throws here, from Combine's call
					// into Path.GetFullPath. This is still the same best-effort cache whose whole
					// contract is "a corrupt file must never fail a sync" -- so skip a poisoned entry
					// rather than let it propagate.
					FileReference? path;
					try
					{
						path = FileReference.Combine(RootDir, entry.RelativePath);
					}
					catch (Exception ex) when (ex is ArgumentException or NotSupportedException)
					{
						// NotSupportedException, not just ArgumentException: Path.GetFullPath (which
						// Combine calls into) also throws this for a ':' that isn't part of a Windows
						// volume identifier -- another way a corrupted RelativePath can fail to resolve.
						continue;
					}
					yield return (path, entry.Length);
				}
			}
		}

		/// <summary>
		/// Number of files recorded
		/// </summary>
		public int Count => _entriesByPath.Count;

		/// <summary>
		/// Removes entries whose on-disk file no longer exists, or whose size no longer matches
		/// what was recorded (e.g. deleted, moved, or overwritten by something outside this
		/// cache's knowledge). Intended to be called after an explicit full-rescan (see
		/// CrossBranchFileCache.BackfillAsync) rather than after every normal sync: a normal sync
		/// only ever touches the subset of files it actually needed, so "not touched this run"
		/// doesn't imply "no longer valid" -- this does a real existence/size check per entry
		/// instead, which is only cheap enough to justify when a full scan is already underway.
		/// Returns the number of entries removed.
		/// </summary>
		public int PruneMissingOrChanged() => PruneMissingOrChanged(1);

		/// <summary>
		/// As <see cref="PruneMissingOrChanged()"/>, checking up to <paramref name="threads"/> files at once
		/// </summary>
		public int PruneMissingOrChanged(int threads) => PruneMissingOrChanged(threads, null);

		/// <summary>
		/// As <see cref="PruneMissingOrChanged(int)"/>. An entry that <paramref name="mayBeLonger"/> picks out, such as a text file, recorded
		/// with the depot's size (LF line endings) and longer on disk where the client writes CRLF, is only stale if its file is missing or
		/// shorter than recorded.
		/// </summary>
		public int PruneMissingOrChanged(int threads, Func<FileHashCacheEntry, bool>? mayBeLonger)
		{
			FileHashCacheEntry[] entries = _entriesByPath.Values.ToArray();
			if (entries.Length == 0)
			{
				// Partitioner.Create rejects an empty range
				return 0;
			}
			List<FileHashCacheEntry> stale = new List<FileHashCacheEntry>();
			// Each check waits on the disk for the file's metadata, so a whole workspace takes minutes on one thread. Ranges of
			// neighbouring entries keep each thread in its own folders.
			Parallel.ForEach(Partitioner.Create(0, entries.Length, 1024), new ParallelOptions { MaxDegreeOfParallelism = Math.Max(threads, 1) }, range =>
			{
				List<FileHashCacheEntry> staleInRange = new List<FileHashCacheEntry>();
				for (int idx = range.Item1; idx < range.Item2; idx++)
				{
					FileHashCacheEntry entry = entries[idx];
					try
					{
						FileInfo info = FileReference.Combine(RootDir, entry.RelativePath).ToFileInfo();
						if (!info.Exists || ((mayBeLonger != null && mayBeLonger(entry)) ? info.Length < entry.Length : info.Length != entry.Length))
						{
							staleInRange.Add(entry);
						}
					}
					catch (Exception ex) when (ex is ArgumentException or NotSupportedException)
					{
						// Same in-place-corruption case as GetCandidatesForDigest (including
						// NotSupportedException for a stray ':' -- see the comment there): a RelativePath
						// that parsed out of Load() without error can still contain a character
						// Path.GetFullPath rejects (e.g. a null byte from bit rot). Since a full rescan is
						// exactly the situation this method exists for, treat an entry that can't even be
						// resolved to a path as stale too, rather than letting it crash the rescan that would otherwise
						// have cleaned it up.
						staleInRange.Add(entry);
					}
				}
				lock (stale)
				{
					stale.AddRange(staleInRange);
				}
			});

			foreach (FileHashCacheEntry entry in stale)
			{
				_entriesByPath.Remove(entry.RelativePath);
				RemoveFromDigestIndex(entry);
			}

			if (stale.Count > 0)
			{
				_dirty = true;
			}

			return stale.Count;
		}

		/// <summary>
		/// Persists any updates made via <see cref="Update"/> since the cache was loaded or last saved.
		/// </summary>
		public void Save()
		{
			if (!_dirty)
			{
				return;
			}

			FileReference tempFile = new FileReference(File.FullName + ".tmp");
			try
			{
				// Inside the try: directory creation can fail for exactly the same reasons (and just
				// as transiently -- a sibling workspace mid-write, a permissions hiccup) as the write
				// below, and this method's whole contract is that none of that fails an otherwise-
				// successful sync.
				UserSettings.CreateConfigDir(UserSettings.GetConfigDir(RootDir));

				using (FileStream stream = FileReference.Open(tempFile, FileMode.Create, FileAccess.Write))
				{
					using BinaryWriter writer = new BinaryWriter(stream, Encoding.UTF8, true);
					writer.Write(Signature);
					writer.Write(_entriesByPath.Count);
					foreach (FileHashCacheEntry entry in _entriesByPath.Values)
					{
						entry.Write(writer);
					}
				}
				FileReference.Move(tempFile, File, overwrite: true);
			}
			catch (IOException)
			{
				// Best-effort cache: a concurrent writer to this same file (a sibling backfill run,
				// or another instance of this same workspace syncing at once) must never fail an
				// otherwise-successful sync. _dirty deliberately stays true, so the accumulated
				// in-memory updates are simply retried on the next Save() call.
				return;
			}
			catch (UnauthorizedAccessException)
			{
				return;
			}

			_dirty = false;
		}
	}
}
