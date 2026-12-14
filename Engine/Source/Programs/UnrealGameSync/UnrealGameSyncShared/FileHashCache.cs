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
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Win32.SafeHandles;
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
	///
	/// The file (version 3) holds the paths, fixed-size records sorted by digest that refer to them, and an index of
	/// the records by path, so that a sibling can be opened with <see cref="OpenForLookup"/> and searched in
	/// place: a sync asks a few thousand "who has this digest?" questions of each sibling, and
	/// loading every sibling's whole cache to answer them (8 million entries, 1.4 GB, for one
	/// primed large workspace) cost far more than the answers. The workspace's own cache is
	/// still loaded whole with <see cref="Load"/>, since a sync updates it. Version 1 and 2 files (every
	/// entry in path order; version 2 adds each entry's depot path hash and type modifiers) are still
	/// read, and are rewritten as version 3 the next time their owner saves.
	/// </summary>
	public sealed class FileHashCache
	{
		const int SignatureV1 = ((int)'U' << 24) | ((int)'F' << 16) | ((int)'H' << 8) | 1;
		// Version 2 adds the depot path hash and type modifiers to each entry
		const int SignatureV2 = ((int)'U' << 24) | ((int)'F' << 16) | ((int)'H' << 8) | 2;
		const int SignatureV3 = ((int)'U' << 24) | ((int)'F' << 16) | ((int)'H' << 8) | 3;

		// Version 3: a 16 byte header (signature, record count, size of the path block), then the path block, then the
		// records sorted by digest, then the path index. Paths go first so that a file cut short (a process killed
		// mid-write) still has a path for every whole record before the cut. A record is the digest (16 bytes), the
		// file's length, the last write time ticks, the offset of its path in the path block (8 bytes each), the path's
		// length in bytes and the revision (4 bytes each), the depot path hash (8 bytes), the type modifiers and 4 spare
		// bytes. The path index has an entry per record, sorted by HashPath: the hash (8 bytes) and the record's index
		// (4 bytes).
		const int HeaderSize = 16;
		const int RecordSize = 64;
		const int PathIndexEntrySize = 12;

		// Set for a cache opened with OpenForLookup: the open file, searched in place, and its path index. _isLookupOnly stays
		// set after Close, so that a closed cache still can't be changed or saved over its owner's file.
		bool _isLookupOnly;
		SafeFileHandle? _lookupHandle;
		int _lookupCount;
		long _lookupPathsOffset;
		long _lookupPathsLength;
		long _lookupRecordsOffset;
		ulong[] _lookupPathHashes = Array.Empty<ulong>();
		int[] _lookupPathRecords = Array.Empty<int>();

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
		/// Opens another workspace's cache for <see cref="GetCandidatesForDigest"/> and <see cref="TryGetEntry"/> only, without
		/// reading its records: a version 3 file is searched in place, and only its path index (12 bytes an entry) is read. The file stays open (with
		/// FileShare.Delete, so its owner can still replace it; this one then goes on reading the version it opened) until
		/// <see cref="Close"/>, or until the handle is finalized. A version 1 or 2, missing or unreadable file is loaded whole instead, as <see cref="Load"/>
		/// would. A cache opened this way can't be updated or saved.
		/// </summary>
		public static FileHashCache OpenForLookup(DirectoryReference rootDir)
		{
			FileReference file = GetFileReference(rootDir);
			SafeFileHandle? handle = null;
			try
			{
				handle = System.IO.File.OpenHandle(file.FullName, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
				Span<byte> header = stackalloc byte[HeaderSize];
				long fileLength = RandomAccess.GetLength(handle);
				if (fileLength >= HeaderSize && TryReadExactly(handle, header, 0) && BinaryPrimitives.ReadInt32LittleEndian(header) == SignatureV3)
				{
					int count = BinaryPrimitives.ReadInt32LittleEndian(header.Slice(4));
					long pathsLength = BinaryPrimitives.ReadInt64LittleEndian(header.Slice(8));
					// Searched in place only when complete; anything shorter is loaded, which keeps what it can
					if (count >= 0 && pathsLength >= 0 && HeaderSize + pathsLength + (long)count * (RecordSize + PathIndexEntrySize) == fileLength)
					{
						FileHashCache cache = new FileHashCache(rootDir, file);
						cache._isLookupOnly = true;
						cache._lookupHandle = handle;
						cache._lookupCount = count;
						cache._lookupPathsOffset = HeaderSize;
						cache._lookupPathsLength = pathsLength;
						cache._lookupRecordsOffset = HeaderSize + pathsLength;
						cache.ReadPathIndex(HeaderSize + pathsLength + (long)count * RecordSize);
						handle = null;
						return cache;
					}
				}
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException)
			{
			}
			finally
			{
				handle?.Dispose();
			}
			return Load(rootDir);
		}

		/// <summary>
		/// Reads the path index of a cache opened for lookup into memory. An index that can't be read leaves the cache
		/// finding nothing by path, which only costs the lookups a match would have saved.
		/// </summary>
		void ReadPathIndex(long offset)
		{
			byte[] index = new byte[(long)_lookupCount * PathIndexEntrySize];
			if (_lookupHandle == null || !TryReadExactly(_lookupHandle, index, offset))
			{
				return;
			}
			ulong[] hashes = new ulong[_lookupCount];
			int[] records = new int[_lookupCount];
			for (int idx = 0; idx < _lookupCount; idx++)
			{
				hashes[idx] = BinaryPrimitives.ReadUInt64LittleEndian(index.AsSpan(idx * PathIndexEntrySize));
				records[idx] = BinaryPrimitives.ReadInt32LittleEndian(index.AsSpan((idx * PathIndexEntrySize) + 8));
			}
			_lookupPathHashes = hashes;
			_lookupPathRecords = records;
		}

		/// <summary>
		/// Reads the whole of a buffer from a file at an offset, however many reads that takes
		/// </summary>
		/// <returns>False if the file ends first</returns>
		static bool TryReadExactly(SafeFileHandle handle, Span<byte> buffer, long offset)
		{
			while (buffer.Length > 0)
			{
				int read = RandomAccess.Read(handle, buffer, offset);
				if (read <= 0)
				{
					return false;
				}
				buffer = buffer.Slice(read);
				offset += read;
			}
			return true;
		}

		/// <summary>
		/// Hashes a workspace-relative path for the path index: FNV-1a over its characters, upper-cased where
		/// <see cref="PathComparer"/> ignores case, so that paths it calls equal hash the same
		/// </summary>
		internal static ulong HashPath(string relativePath)
		{
			bool ignoreCase = !ReferenceEquals(PathComparer, StringComparer.Ordinal);
			if (ignoreCase && !Ascii.IsValid(relativePath))
			{
				// Upper-cased as a whole, since ignoring case pairs up characters outside the BMP, which one char at a time doesn't
				relativePath = relativePath.ToUpperInvariant();
			}
			ulong hash = 14695981039346656037UL;
			foreach (char character in relativePath)
			{
				hash ^= ignoreCase ? Char.ToUpperInvariant(character) : character;
				hash *= 1099511628211UL;
			}
			return hash;
		}

		/// <summary>
		/// The entry for a path in a cache opened for lookup: a binary search of the path index, then a read of each
		/// record with that hash and its path, to tell the path apart from another with the same hash
		/// </summary>
		FileHashCacheEntry? LookUpPath(string relativePath)
		{
			ulong hash = HashPath(relativePath);
			int idx = Array.BinarySearch(_lookupPathHashes, hash);
			if (idx < 0)
			{
				return null;
			}
			while (idx > 0 && _lookupPathHashes[idx - 1] == hash)
			{
				idx--;
			}

			// No lock: the handle is read once, and a read on it after Close throws ObjectDisposedException (caught below), so
			// lookups from every batch worker run at once
			SafeFileHandle? handle = Volatile.Read(ref _lookupHandle);
			if (handle == null || handle.IsClosed)
			{
				return null;
			}

			byte[] record = new byte[RecordSize];
			try
			{
				for (; idx < _lookupPathHashes.Length && _lookupPathHashes[idx] == hash; idx++)
				{
					int recordIdx = _lookupPathRecords[idx];
					if (recordIdx < 0 || recordIdx >= _lookupCount || !TryReadExactly(handle, record, _lookupRecordsOffset + (long)recordIdx * RecordSize))
					{
						continue;
					}
					long pathOffset = BinaryPrimitives.ReadInt64LittleEndian(record.AsSpan(32));
					int pathLength = BinaryPrimitives.ReadInt32LittleEndian(record.AsSpan(40));
					// Within the path block, written so that it can't overflow
					if (pathOffset < 0 || pathLength <= 0 || pathLength > _lookupPathsLength || pathOffset > _lookupPathsLength - pathLength)
					{
						continue;
					}
					byte[] path = new byte[pathLength];
					if (!TryReadExactly(handle, path, _lookupPathsOffset + pathOffset))
					{
						continue;
					}
					FileHashCacheEntry? entry = MakeEntry(record, path);
					if (entry != null && PathComparer.Equals(entry.RelativePath, relativePath))
					{
						return entry;
					}
				}
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException or ObjectDisposedException)
			{
			}
			return null;
		}

		/// <summary>
		/// Whether this cache was opened with <see cref="OpenForLookup"/> and is searched in place
		/// </summary>
		public bool IsLookupOnly => _isLookupOnly;

		/// <summary>
		/// Closes a cache opened for lookup, after which it finds nothing. Does nothing for a loaded cache, and is safe to
		/// call more than once.
		/// </summary>
		public void Close()
		{
			// Lookups take the handle without a lock, and a read on a handle closed meanwhile throws ObjectDisposedException, which
			// they treat as finding nothing
			Interlocked.Exchange(ref _lookupHandle, null)?.Dispose();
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
					if (signature == SignatureV1 || signature == SignatureV2)
					{
						int count = reader.ReadInt32();
						for (int idx = 0; idx < count; idx++)
						{
							cache.AddInternal(new FileHashCacheEntry(reader, signature == SignatureV2));
						}
					}
					else if (signature == SignatureV3)
					{
						cache.LoadVersion3(stream);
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

		/// <summary>
		/// Reads a whole version 3 file (positioned just past its signature) into the in-memory indexes. Records read
		/// before any damage are kept, as for version 1. The path index isn't needed for that.
		/// </summary>
		void LoadVersion3(FileStream stream)
		{
			Span<byte> header = stackalloc byte[HeaderSize - 4];
			stream.ReadExactly(header);
			int count = BinaryPrimitives.ReadInt32LittleEndian(header);
			long pathsLength = BinaryPrimitives.ReadInt64LittleEndian(header.Slice(4));
			if (count < 0 || pathsLength < 0 || pathsLength > stream.Length - HeaderSize)
			{
				return;
			}

			// Whole records only: a file cut short keeps every record before the cut
			long recordsOffset = HeaderSize + pathsLength;
			long available = Math.Min((long)count, (stream.Length - recordsOffset) / RecordSize);

			// The records and the paths are both read a block at a time, so that a large cache (a gigabyte of paths and half
			// that of records) isn't read into two arrays first, and a path block over 2 GB still loads. The paths are written in
			// the records' order, so the path block is read through once. Both are read at their offsets, and the stream isn't
			// read from again, since reads on its handle move the position it keeps.
			SafeFileHandle handle = stream.SafeFileHandle;
			PathBlockReader paths = new PathBlockReader(handle, HeaderSize, pathsLength);
			byte[] records = new byte[(int)Math.Min(available, RecordsPerRead) * RecordSize];
			for (long first = 0; first < available; first += RecordsPerRead)
			{
				int numRecords = (int)Math.Min(available - first, RecordsPerRead);
				if (!TryReadExactly(handle, records.AsSpan(0, numRecords * RecordSize), recordsOffset + (first * RecordSize)))
				{
					return;
				}
				for (int idx = 0; idx < numRecords; idx++)
				{
					FileHashCacheEntry? entry = ReadRecord(records.AsSpan(idx * RecordSize, RecordSize), paths);
					if (entry != null)
					{
						AddInternal(entry);
					}
				}
			}
		}

		const int RecordsPerRead = 16384;

		/// <summary>
		/// Reads paths from a version 3 file's path block through a buffer that moves forward as they're asked for
		/// </summary>
		sealed class PathBlockReader
		{
			readonly SafeFileHandle _handle;
			readonly long _blockOffset;
			readonly long _blockLength;
			byte[] _buffer = new byte[1024 * 1024];
			long _bufferStart;
			int _bufferLength;

			public PathBlockReader(SafeFileHandle handle, long blockOffset, long blockLength)
			{
				_handle = handle;
				_blockOffset = blockOffset;
				_blockLength = blockLength;
			}

			public long BlockLength => _blockLength;

			/// <summary>
			/// The bytes of a path, by its offset in the block, which the caller has checked lies within it
			/// </summary>
			public ReadOnlySpan<byte> Get(long offset, int length)
			{
				if (offset < _bufferStart || offset - _bufferStart > _bufferLength - length)
				{
					if (length > _buffer.Length)
					{
						_buffer = new byte[length];
					}
					int fill = (int)Math.Min(_buffer.Length, _blockLength - offset);
					if (!TryReadExactly(_handle, _buffer.AsSpan(0, fill), _blockOffset + offset))
					{
						throw new EndOfStreamException();
					}
					_bufferStart = offset;
					_bufferLength = fill;
				}
				return _buffer.AsSpan((int)(offset - _bufferStart), length);
			}
		}

		static FileHashCacheEntry? ReadRecord(ReadOnlySpan<byte> record, PathBlockReader paths)
		{
			long pathOffset = BinaryPrimitives.ReadInt64LittleEndian(record.Slice(32));
			int pathLength = BinaryPrimitives.ReadInt32LittleEndian(record.Slice(40));
			// Within the path block, written so that it can't overflow
			if (pathOffset < 0 || pathLength <= 0 || pathLength > paths.BlockLength || pathOffset > paths.BlockLength - pathLength)
			{
				return null;
			}
			return MakeEntry(record, paths.Get(pathOffset, pathLength));
		}

		static FileHashCacheEntry? MakeEntry(ReadOnlySpan<byte> record, ReadOnlySpan<byte> pathBytes)
		{
			long ticks = BinaryPrimitives.ReadInt64LittleEndian(record.Slice(24));
			if (ticks < DateTime.MinValue.Ticks || ticks > DateTime.MaxValue.Ticks)
			{
				return null;
			}
			Md5Hash digest = new Md5Hash(record.Slice(0, Md5Hash.NumBytes).ToArray());
			long length = BinaryPrimitives.ReadInt64LittleEndian(record.Slice(16));
			int revision = BinaryPrimitives.ReadInt32LittleEndian(record.Slice(44));
			ulong depotFileHash = BinaryPrimitives.ReadUInt64LittleEndian(record.Slice(48));
			int typeModifiers = BinaryPrimitives.ReadInt32LittleEndian(record.Slice(56));
			return new FileHashCacheEntry(Encoding.UTF8.GetString(pathBytes), digest, revision, length, new DateTime(ticks, DateTimeKind.Utc), depotFileHash, typeModifiers);
		}

		/// <summary>
		/// The entries with this digest in a cache opened for lookup: a binary search of the records, which are sorted by
		/// digest, then a read of each match's path. A record that can't be read is skipped, like a corrupt entry anywhere
		/// else in this cache.
		/// </summary>
		List<FileHashCacheEntry> LookUp(Md5Hash digest)
		{
			List<FileHashCacheEntry> matches = new List<FileHashCacheEntry>();
			// No lock: the handle is read once, and a read on it after Close throws ObjectDisposedException (caught below), so
			// lookups from every batch worker run at once
			SafeFileHandle? handle = Volatile.Read(ref _lookupHandle);
			if (handle == null || handle.IsClosed)
			{
				return matches;
			}

			ReadOnlySpan<byte> wanted = digest.Span;
			byte[] record = new byte[RecordSize];
			try
			{
				// Lower bound: the first record whose digest isn't less than the one wanted
				int low = 0;
				int high = _lookupCount;
				while (low < high)
				{
					int mid = low + ((high - low) / 2);
					if (!TryReadExactly(handle, record, _lookupRecordsOffset + (long)mid * RecordSize))
					{
						return matches;
					}
					if (record.AsSpan(0, Md5Hash.NumBytes).SequenceCompareTo(wanted) < 0)
					{
						low = mid + 1;
					}
					else
					{
						high = mid;
					}
				}

				for (int idx = low; idx < _lookupCount; idx++)
				{
					if (!TryReadExactly(handle, record, _lookupRecordsOffset + (long)idx * RecordSize) || !record.AsSpan(0, Md5Hash.NumBytes).SequenceEqual(wanted))
					{
						break;
					}
					long pathOffset = BinaryPrimitives.ReadInt64LittleEndian(record.AsSpan(32));
					int pathLength = BinaryPrimitives.ReadInt32LittleEndian(record.AsSpan(40));
					// Within the path block, written so that it can't overflow
					if (pathOffset < 0 || pathLength <= 0 || pathLength > _lookupPathsLength || pathOffset > _lookupPathsLength - pathLength)
					{
						continue;
					}
					byte[] path = new byte[pathLength];
					if (!TryReadExactly(handle, path, _lookupPathsOffset + pathOffset))
					{
						continue;
					}
					FileHashCacheEntry? entry = MakeEntry(record, path);
					if (entry != null)
					{
						matches.Add(entry);
					}
				}
			}
			catch (Exception ex) when (ex is IOException or UnauthorizedAccessException or ArgumentException or ObjectDisposedException)
			{
			}
			return matches;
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
			ThrowIfLookupOnly();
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
			if (_isLookupOnly)
			{
				return LookUpPath(relativePath);
			}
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
			List<FileHashCacheEntry>? list;
			if (_isLookupOnly)
			{
				list = LookUp(digest);
			}
			else if (!_entriesByDigest.TryGetValue(digest, out list))
			{
				list = null;
			}
			if (list != null)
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
			ThrowIfLookupOnly();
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
			ThrowIfLookupOnly();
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
					WriteVersion3(stream);
				}

				// Siblings keep this file open while they search it (see OpenForLookup), and a plain
				// replace (MoveFileEx) fails on a file another process has open, even with delete
				// sharing. A POSIX-semantics rename replaces it anyway: the name moves to the new file,
				// and a sibling's open handle goes on reading the old one until it closes it.
				if (NativeFileOps.TryReplaceIgnoringReadOnly(tempFile, File) != NativeFileOps.Result.Succeeded)
				{
					FileReference.Move(tempFile, File, overwrite: true);
				}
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

		void ThrowIfLookupOnly()
		{
			if (_isLookupOnly)
			{
				throw new InvalidOperationException("A cache opened for lookup can't be changed");
			}
		}

		/// <summary>
		/// Writes the version 3 file: the paths, the records sorted by digest (then path, so the output is stable), then the
		/// path index
		/// </summary>
		void WriteVersion3(Stream stream)
		{
			List<FileHashCacheEntry> entries = _entriesByPath.Values.ToList();
			entries.Sort((a, b) =>
			{
				int compare = a.Digest.Span.SequenceCompareTo(b.Digest.Span);
				return (compare != 0) ? compare : String.CompareOrdinal(a.RelativePath, b.RelativePath);
			});

			// Two passes, so that only the sorted entries and the path index are held in memory: every record gives its path's offset,
			// so the size of each path comes first, then everything is written straight to the stream. A large workspace's paths
			// come to around a gigabyte, too much to build up in memory at the end of a sync.
			int[] pathLengths = new int[entries.Count];
			ulong[] pathHashes = new ulong[entries.Count];
			int[] pathRecords = new int[entries.Count];
			long pathsLength = 0;
			int maxPathLength = 0;
			for (int idx = 0; idx < entries.Count; idx++)
			{
				string relativePath = entries[idx].RelativePath;
				pathLengths[idx] = Encoding.UTF8.GetByteCount(relativePath);
				pathsLength += pathLengths[idx];
				maxPathLength = Math.Max(maxPathLength, pathLengths[idx]);
				pathHashes[idx] = HashPath(relativePath);
				pathRecords[idx] = idx;
			}
			Array.Sort(pathHashes, pathRecords);

			using BufferedStream output = new BufferedStream(stream, 1024 * 1024);

			Span<byte> header = stackalloc byte[HeaderSize];
			BinaryPrimitives.WriteInt32LittleEndian(header, SignatureV3);
			BinaryPrimitives.WriteInt32LittleEndian(header.Slice(4), entries.Count);
			BinaryPrimitives.WriteInt64LittleEndian(header.Slice(8), pathsLength);
			output.Write(header);

			byte[] pathBytes = new byte[Math.Max(maxPathLength, 1)];
			foreach (FileHashCacheEntry entry in entries)
			{
				int length = Encoding.UTF8.GetBytes(entry.RelativePath, pathBytes);
				output.Write(pathBytes, 0, length);
			}

			// Every field is written for each record, but the last 4 bytes are spare and stay zero
			byte[] record = new byte[RecordSize];
			long pathOffset = 0;
			for (int idx = 0; idx < entries.Count; idx++)
			{
				FileHashCacheEntry entry = entries[idx];
				entry.Digest.Span.CopyTo(record);
				BinaryPrimitives.WriteInt64LittleEndian(record.AsSpan(16), entry.Length);
				BinaryPrimitives.WriteInt64LittleEndian(record.AsSpan(24), entry.LastWriteTimeUtc.Ticks);
				BinaryPrimitives.WriteInt64LittleEndian(record.AsSpan(32), pathOffset);
				BinaryPrimitives.WriteInt32LittleEndian(record.AsSpan(40), pathLengths[idx]);
				BinaryPrimitives.WriteInt32LittleEndian(record.AsSpan(44), entry.Revision);
				BinaryPrimitives.WriteUInt64LittleEndian(record.AsSpan(48), entry.DepotFileHash);
				BinaryPrimitives.WriteInt32LittleEndian(record.AsSpan(56), entry.TypeModifiers);
				output.Write(record);
				pathOffset += pathLengths[idx];
			}

			byte[] indexEntry = new byte[PathIndexEntrySize];
			for (int idx = 0; idx < entries.Count; idx++)
			{
				BinaryPrimitives.WriteUInt64LittleEndian(indexEntry, pathHashes[idx]);
				BinaryPrimitives.WriteInt32LittleEndian(indexEntry.AsSpan(8), pathRecords[idx]);
				output.Write(indexEntry);
			}
		}
	}
}
