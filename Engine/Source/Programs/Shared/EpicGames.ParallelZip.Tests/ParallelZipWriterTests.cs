// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.IO.Hashing;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using EpicGames.Core;

namespace EpicGames.ParallelZip.Tests;

[TestClass]
public class ParallelZipWriterTests
{
	[TestInitialize]
	public void Setup()
	{
		_tempDir = new DirectoryReference(Path.Combine(Path.GetTempPath(), $"ParallelZipWriterTests-{Guid.NewGuid():N}"));
		_sourceDir = DirectoryReference.Combine(_tempDir, "Source");
		_zipFile = FileReference.Combine(_tempDir, "Test.zip");
		DirectoryReference.CreateDirectory(_sourceDir);
	}

	[TestCleanup]
	public void Cleanup()
	{
		if (DirectoryReference.Exists(_tempDir))
		{
			FileUtils.ForceDeleteDirectory(_tempDir);
		}
	}

	[TestMethod]
	public async Task SingleSmallFileAsync()
	{
		List<ParallelZipEntry> entries = EntriesFor(WriteSourceFile("Hello.txt", 1024, 1));
		ParallelZipStats stats = await ParallelZipWriter.CreateAsync(_zipFile, entries);

		Assert.AreEqual(1, stats.EntryCount);
		Assert.AreEqual(1024, stats.UncompressedSize);
		Assert.AreEqual(_zipFile.ToFileInfo().Length, stats.CompressedSize);
		await AssertArchiveMatchesSourcesAsync(entries);
	}

	[TestMethod]
	public async Task EmptyFileAsync()
	{
		List<ParallelZipEntry> entries = EntriesFor(WriteSourceFile("Empty.bin", 0, 1));
		await ParallelZipWriter.CreateAsync(_zipFile, entries);
		await AssertArchiveMatchesSourcesAsync(entries);
	}

	[TestMethod]
	public async Task EmptyArchiveAsync()
	{
		ParallelZipStats stats = await ParallelZipWriter.CreateAsync(_zipFile, []);

		Assert.AreEqual(0, stats.EntryCount);
		using ZipArchive archive = await ZipFile.OpenReadAsync(_zipFile.FullName, default);
		Assert.AreEqual(0, archive.Entries.Count);
	}

	/// <summary>
	/// The core of the design: a file large enough to be split over many blocks must still decompress to exactly its
	/// original contents, because the per-block deflate streams are concatenated rather than produced as one stream.
	/// </summary>
	[TestMethod]
	public async Task FileSpanningManyChunksAsync()
	{
		List<ParallelZipEntry> entries = EntriesFor(WriteSourceFile("Big.bin", 5 * 1024 * 1024 + 12345, 7));
		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024, MaxWorkers: 8));
		await AssertArchiveMatchesSourcesAsync(entries);
		AssertNoTrailingCompressedData();
	}

	[TestMethod]
	public async Task FileExactlyOnChunkBoundaryAsync()
	{
		List<ParallelZipEntry> entries = EntriesFor(WriteSourceFile("Exact.bin", 256 * 1024, 11));
		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024, MaxWorkers: 4));
		await AssertArchiveMatchesSourcesAsync(entries);
	}

	[TestMethod]
	public async Task IncompressibleContentSpanningChunksAsync()
	{
		// A full byte alphabet gives deflate nothing to work with, so every block falls back to stored blocks.
		List<ParallelZipEntry> entries = EntriesFor(WriteSourceFile("Random.bin", 1024 * 1024, 13, alphabet: 256));
		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024, MaxWorkers: 4));
		await AssertArchiveMatchesSourcesAsync(entries);
		AssertNoTrailingCompressedData();
	}

	/// <summary>
	/// The output is buffered, and a local header is patched with its CRC and compressed size only once the entry's last
	/// block has been written. For an entry whose compressed data is larger than that buffer, the header has already been
	/// flushed to the file by then, so the patch has to find it there rather than in memory.
	/// </summary>
	[TestMethod]
	public async Task EntryLargerThanTheOutputBufferPatchesItsHeaderOnDiskAsync()
	{
		// Incompressible, so the compressed data comfortably exceeds the four megabyte output buffer.
		List<ParallelZipEntry> entries = EntriesFor(WriteSourceFile("Huge.bin", 12 * 1024 * 1024, 71, alphabet: 256));
		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024, MaxWorkers: 8));

		await AssertArchiveMatchesSourcesAsync(entries);
		AssertNoTrailingCompressedData();
	}

	/// <summary>
	/// Enough entries to cross the reader's open batching, so that batch boundaries cannot disturb archive order.
	/// </summary>
	[TestMethod]
	public async Task MoreEntriesThanTheOpenBatchPreserveOrderAsync()
	{
		List<FileReference> files = [];
		for (int idx = 0; idx < 1100; idx++)
		{
			files.Add(WriteSourceFile($"Batch/{idx / 100:00}/File{idx:0000}.bin", idx % 13 == 0 ? 0 : 1 + (idx * 37) % 5000, idx));
		}

		List<ParallelZipEntry> entries = EntriesFor([.. files]);
		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024, MaxWorkers: 16));
		await AssertArchiveMatchesSourcesAsync(entries);
	}

	[TestMethod]
	public async Task ManyFilesPreserveOrderAsync()
	{
		List<FileReference> files = [];
		for (int idx = 0; idx < 200; idx++)
		{
			files.Add(WriteSourceFile($"Dir{idx % 7}/File{idx:0000}.bin", (idx * 991) % 40000, idx));
		}

		List<ParallelZipEntry> entries = EntriesFor([.. files]);
		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024, MaxWorkers: 16));
		await AssertArchiveMatchesSourcesAsync(entries);
	}

	[TestMethod]
	public async Task MixedSizesAcrossManyWorkersAsync()
	{
		List<FileReference> files = [];
		int[] sizes = [0, 1, 1023, 64 * 1024, 64 * 1024 + 1, 300 * 1024, 1024 * 1024, 17];
		for (int idx = 0; idx < sizes.Length; idx++)
		{
			files.Add(WriteSourceFile($"Mixed/File{idx}.bin", sizes[idx], idx + 100));
		}

		List<ParallelZipEntry> entries = EntriesFor([.. files]);
		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024, MaxWorkers: 32, QueueDepth: 1));
		await AssertArchiveMatchesSourcesAsync(entries);
		AssertNoTrailingCompressedData();
	}

	[TestMethod]
	public async Task NoCompressionStoresEntriesAsync()
	{
		FileReference file = WriteSourceFile("Stored.bin", 300 * 1024, 21);
		List<ParallelZipEntry> entries = [new ParallelZipEntry(file, "Stored.bin", 0, CompressionLevel.NoCompression)];
		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024));

		await AssertArchiveMatchesSourcesAsync(entries);

		using ZipArchive archive = await ZipFile.OpenReadAsync(_zipFile.FullName, default);
		Assert.AreEqual(archive.Entries[0].Length, archive.Entries[0].CompressedLength);
	}

	[TestMethod]
	[DataRow(1)]
	[DataRow(4)]
	[DataRow(16)]
	[DataRow(16384)]
	[DataRow(32768)]
	public async Task AlignsStoredEntryDataAsync(int alignment)
	{
		FileReference file = WriteSourceFile("Stored.bin", 17, 21);
		List<ParallelZipEntry> entries =
		[
			new(file, "a", CompressionLevel: CompressionLevel.NoCompression),
			new(file, "Compressed.txt"),
			new(file, "Dir/你好.bin", CompressionLevel: CompressionLevel.NoCompression),
		];
		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(StoredEntryAlignment: alignment));
		await AssertArchiveMatchesSourcesAsync(entries);

		byte[] archive = await FileReference.ReadAllBytesAsync(_zipFile);
		int offset = 0;
		foreach (ParallelZipEntry entry in entries)
		{
			Assert.AreEqual(ZipFormat.LocalFileHeaderSignature, BitConverter.ToUInt32(archive, offset));
			int extraLength = BitConverter.ToUInt16(archive, offset + 28);
			int dataOffset = offset + ZipFormat.LocalFileHeaderSize + Encoding.UTF8.GetByteCount(entry.Name) + extraLength;
			if (entry.CompressionLevel == CompressionLevel.NoCompression && alignment > 1)
			{
				Assert.AreEqual(0, dataOffset % alignment);
				if (extraLength > 0)
				{
					ReadOnlySpan<byte> field = archive.AsSpan(dataOffset - extraLength, extraLength);
					Assert.AreEqual(0xD935, BinaryPrimitives.ReadUInt16LittleEndian(field));
					Assert.AreEqual(extraLength - 4, BinaryPrimitives.ReadUInt16LittleEndian(field[2..]));
					Assert.AreEqual(alignment, BinaryPrimitives.ReadUInt16LittleEndian(field[4..]));
				}
			}
			else
			{
				Assert.AreEqual(0, extraLength);
			}
			offset = dataOffset + BitConverter.ToInt32(archive, offset + 18);
		}
	}

	[TestMethod]
	public async Task ExternalAttributesArePreservedAsync()
	{
		FileReference file = WriteSourceFile("Tool.sh", 512, 31);
		const int Attributes = 0b_111_111_101 << 16;

		List<ParallelZipEntry> entries = [new ParallelZipEntry(file, "Tool.sh", Attributes)];
		await ParallelZipWriter.CreateAsync(_zipFile, entries);

		using ZipArchive archive = await ZipFile.OpenReadAsync(_zipFile.FullName, default);
		Assert.AreEqual(Attributes, archive.Entries[0].ExternalAttributes);
	}

	[TestMethod]
	public async Task NonAsciiEntryNamesAsync()
	{
		FileReference file = WriteSourceFile("Plain.txt", 256, 41);
		List<ParallelZipEntry> entries = [new ParallelZipEntry(file, "Dir/éü你好.txt")];

		await ParallelZipWriter.CreateAsync(_zipFile, entries);

		using ZipArchive archive = await ZipFile.OpenReadAsync(_zipFile.FullName, default);
		Assert.AreEqual("Dir/éü你好.txt", archive.Entries[0].FullName);
	}

	[TestMethod]
	public async Task LastWriteTimeIsPreservedToDosResolutionAsync()
	{
		FileReference file = WriteSourceFile("Dated.bin", 128, 51);
		DateTime expected = new(2021, 6, 15, 10, 20, 30, DateTimeKind.Unspecified);
		File.SetLastWriteTime(file.FullName, expected);

		await ParallelZipWriter.CreateAsync(_zipFile, EntriesFor(file));

		using ZipArchive archive = await ZipFile.OpenReadAsync(_zipFile.FullName, default);
		DateTime actual = archive.Entries[0].LastWriteTime.DateTime;
		Assert.AreEqual(expected, actual, $"Expected {expected:O} but got {actual:O}");
	}

	/// <summary>
	/// A block size whose worst case compressed form would not fit in an int used to reach a cast and produce a negative
	/// buffer capacity, so it has to be rejected up front.
	/// </summary>
	[TestMethod]
	public async Task OutOfRangeChunkSizeThrowsAsync()
	{
		List<ParallelZipEntry> entries = EntriesFor(WriteSourceFile("Small.bin", 64, 61));

		// Anything whose bound overflows an int, including the values that used to cast to a negative capacity.
		foreach (int chunkSize in new[] { 1_900_000_000, 2_000_000_000, Int32.MaxValue })
		{
			await Assert.ThrowsExactlyAsync<ArgumentOutOfRangeException>(
				async () => await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: chunkSize)),
				$"Expected a block size of {chunkSize:n0} to be rejected");
		}

		foreach (int chunkSize in new[] { Int32.MinValue, -1, 0, ParallelZipWriter.MinChunkSize - 1 })
		{
			await Assert.ThrowsExactlyAsync<ArgumentOutOfRangeException>(
				async () => await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: chunkSize)),
				$"Expected a block size of {chunkSize:n0} to be rejected");
		}
	}

	/// <summary>
	/// The caller's token is linked into the one the reader and the workers watch, so cancelling it has to stop the whole
	/// pipeline rather than only being noticed by the writer.
	/// </summary>
	[TestMethod]
	public async Task CancellationStopsTheWriteAsync()
	{
		List<FileReference> files = [];
		for (int idx = 0; idx < 400; idx++)
		{
			files.Add(WriteSourceFile($"Cancel/File{idx:0000}.bin", 128 * 1024, idx));
		}

		using CancellationTokenSource cancellationSource = new();
		await cancellationSource.CancelAsync();

		// Not ThrowsExactly: the concrete type is TaskCanceledException, which derives from this.
		await Assert.ThrowsAsync<OperationCanceledException>(
			async () => await ParallelZipWriter.CreateAsync(_zipFile, EntriesFor([.. files]), new ParallelZipOptions(ChunkSize: 64 * 1024, MaxWorkers: 4), cancellationSource.Token));
	}

	[TestMethod]
	public async Task MissingSourceFileThrowsAsync()
	{
		List<ParallelZipEntry> entries = [new ParallelZipEntry(FileReference.Combine(_sourceDir, "Absent.bin"), "Absent.bin")];
		await Assert.ThrowsExactlyAsync<AggregateException>(async () => await ParallelZipWriter.CreateAsync(_zipFile, entries));
	}

	/// <summary>
	/// Output must be identical no matter how the input is divided into blocks, and must match what the framework writer
	/// produces for the same input at the same level, entry for entry.
	/// </summary>
	[TestMethod]
	public async Task MatchesFrameworkWriterContentsAsync()
	{
		List<FileReference> files = [];
		for (int idx = 0; idx < 25; idx++)
		{
			files.Add(WriteSourceFile($"Compare/File{idx:00}.bin", 1 + (idx * 37813) % 500000, idx + 7));
		}

		List<ParallelZipEntry> entries = EntriesFor([.. files]);

		FileReference reference = FileReference.Combine(_tempDir, "Reference.zip");
		await using (ZipArchive archive = await ZipFile.OpenAsync(reference.FullName, ZipArchiveMode.Create, default))
		{
			foreach (ParallelZipEntry entry in entries)
			{
				await archive.CreateEntryFromFileAsync(entry.File.FullName, entry.Name, CompressionLevel.Fastest, default);
			}
		}

		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024, MaxWorkers: 8));

		// The payloads, which is what the name of this test promises. Every field compared below is read from the central
		// directory and derived from the uncompressed input, so a writer that assembled its deflate blocks wrongly would
		// satisfy all of them.
		await AssertArchiveMatchesSourcesAsync(entries);

		using ZipArchive expected = await ZipFile.OpenReadAsync(reference.FullName, default);
		using ZipArchive actual = await ZipFile.OpenReadAsync(_zipFile.FullName, default);

		Assert.AreEqual(expected.Entries.Count, actual.Entries.Count);
		for (int idx = 0; idx < expected.Entries.Count; idx++)
		{
			Assert.AreEqual(expected.Entries[idx].FullName, actual.Entries[idx].FullName);
			Assert.AreEqual(expected.Entries[idx].Length, actual.Entries[idx].Length);
			Assert.AreEqual(expected.Entries[idx].Crc32, actual.Entries[idx].Crc32);
		}
	}

	/// <summary>
	/// An entry carrying a Unix mode has to be marked as Unix made, or readers discard the mode and the executable bit on
	/// a staged Mac or Linux binary is lost. The archive here is written on whatever platform the test runs on, which is
	/// the point: the marking follows the mode that was asked for, not the host that wrote it.
	/// </summary>
	[TestMethod]
	public async Task EntriesCarryingAUnixModeAreMarkedUnixMadeAsync()
	{
		const int Executable = 0x8000 | 0b_111_111_101; // S_IFREG | rwx rwx r-x

		FileReference file = WriteSourceFile("Binary", 4096, 1);
		List<ParallelZipEntry> entries = [new(file, "Binary", Executable << 16)];

		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024));

		List<(int Host, uint ExternalAttributes)> recorded = ReadCentralDirectoryAttributes();
		Assert.AreEqual(1, recorded.Count);
		Assert.AreEqual(ZipFormat.HostUnix, recorded[0].Host, "An entry with a Unix mode must be marked as Unix made");
		Assert.AreEqual((uint)Executable, recorded[0].ExternalAttributes >> 16, "The mode must survive unchanged");
	}

	/// <summary>
	/// The converse: claiming a Unix host for an entry that recorded no mode would declare mode 0000, which is worse than
	/// saying nothing at all.
	/// </summary>
	[TestMethod]
	public async Task EntriesWithoutAUnixModeAreNotMarkedUnixMadeAsync()
	{
		List<ParallelZipEntry> entries = EntriesFor(WriteSourceFile("Plain.bin", 4096, 1));
		Assert.AreEqual(0, entries[0].ExternalAttributes, "This test is only meaningful for the default attributes");

		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024));

		List<(int Host, uint ExternalAttributes)> recorded = ReadCentralDirectoryAttributes();
		Assert.AreEqual(1, recorded.Count);
		Assert.AreEqual(ZipFormat.HostMsDos, recorded[0].Host);
		Assert.AreEqual(0u, recorded[0].ExternalAttributes);
	}

	/// <summary>
	/// The host byte is per entry, so one archive can hold both kinds at once.
	/// </summary>
	[TestMethod]
	public async Task HostByteIsDecidedPerEntryAsync()
	{
		const int Mode = 0x8000 | 0b_110_110_100;

		FileReference withMode = WriteSourceFile("WithMode.bin", 4096, 1);
		FileReference withoutMode = WriteSourceFile("WithoutMode.bin", 4096, 2);
		List<ParallelZipEntry> entries =
		[
			new(withMode, "WithMode.bin", Mode << 16),
			new(withoutMode, "WithoutMode.bin"),
		];

		await ParallelZipWriter.CreateAsync(_zipFile, entries, new ParallelZipOptions(ChunkSize: 64 * 1024));

		List<(int Host, uint ExternalAttributes)> recorded = ReadCentralDirectoryAttributes();
		Assert.AreEqual(2, recorded.Count);
		Assert.AreEqual(ZipFormat.HostUnix, recorded[0].Host);
		Assert.AreEqual(ZipFormat.HostMsDos, recorded[1].Host);
	}

	private DirectoryReference _tempDir = null!;
	private DirectoryReference _sourceDir = null!;
	private FileReference _zipFile = null!;

	/// <summary>
	/// Writes a source file whose contents are pseudo-random but deterministic, with a tunable amount of redundancy so
	/// that the compression path is actually exercised.
	/// </summary>
	private FileReference WriteSourceFile(string name, int length, int seed, int alphabet = 32)
	{
		FileReference file = FileReference.Combine(_sourceDir, name);
		DirectoryReference.CreateDirectory(file.Directory);

		byte[] data = new byte[length];
		Random random = new(seed);
		for (int idx = 0; idx < length; idx++)
		{
			data[idx] = (byte)random.Next(alphabet);
		}

		FileReference.WriteAllBytes(file, data);
		return file;
	}

	private List<ParallelZipEntry> EntriesFor(params FileReference[] files)
		=> [.. files.Select(x => new ParallelZipEntry(x, x.MakeRelativeTo(_sourceDir).Replace(Path.DirectorySeparatorChar, '/')))];

	/// <summary>
	/// Reads the archive back with the framework's own reader and checks that every entry matches the file it came from.
	/// </summary>
	private async Task AssertArchiveMatchesSourcesAsync(IReadOnlyList<ParallelZipEntry> entries)
	{
		using ZipArchive archive = await ZipFile.OpenReadAsync(_zipFile.FullName, default);

		Assert.AreEqual(entries.Count, archive.Entries.Count);

		for (int idx = 0; idx < entries.Count; idx++)
		{
			ParallelZipEntry expected = entries[idx];
			ZipArchiveEntry actual = archive.Entries[idx];

			Assert.AreEqual(expected.Name, actual.FullName);

			byte[] expectedData = await FileReference.ReadAllBytesAsync(expected.File, default);
			Assert.AreEqual(expectedData.Length, actual.Length, $"Length mismatch for {expected.Name}");

			using MemoryStream buffer = new();
			await using (Stream stream = await actual.OpenAsync(default))
			{
				await stream.CopyToAsync(buffer);
			}

			CollectionAssert.AreEqual(expectedData, buffer.ToArray(), $"Content mismatch for {expected.Name}");
			Assert.AreEqual(Crc32.HashToUInt32(expectedData), (uint)actual.Crc32, $"CRC mismatch for {expected.Name}");
		}
	}

	/// <summary>
	/// Reads every central directory header in the archive and returns its version made by and external attributes.
	/// </summary>
	/// <remarks>
	/// These are read from the bytes rather than through <see cref="ZipArchive"/> because the framework does not surface
	/// the host byte at all, which is the half of the pair under test.
	/// </remarks>
	private List<(int Host, uint ExternalAttributes)> ReadCentralDirectoryAttributes()
	{
		byte[] archive = FileReference.ReadAllBytes(_zipFile);
		List<(int, uint)> entries = [];

		for (int offset = 0; offset + ZipFormat.CentralDirectoryHeaderSize <= archive.Length; offset++)
		{
			if (BinaryPrimitives.ReadUInt32LittleEndian(archive.AsSpan(offset)) != ZipFormat.CentralDirectoryHeaderSignature)
			{
				continue;
			}

			entries.Add((
				BinaryPrimitives.ReadUInt16LittleEndian(archive.AsSpan(offset + 4)) >> 8,
				BinaryPrimitives.ReadUInt32LittleEndian(archive.AsSpan(offset + 38))));
		}

		return entries;
	}

	/// <summary>
	/// Walks the archive's local file headers and checks that each entry's deflate stream ends exactly where its recorded
	/// compressed size says it does. Lenient readers, including the framework's own, stop at the first final block and
	/// never notice bytes left over after it; strict ones reject the archive.
	/// </summary>
	private void AssertNoTrailingCompressedData()
	{
		byte[] archive = FileReference.ReadAllBytes(_zipFile);
		int offset = 0;

		while (offset + 30 <= archive.Length && BitConverter.ToUInt32(archive, offset) == 0x04034b50)
		{
			ushort method = BitConverter.ToUInt16(archive, offset + 8);
			long compressedSize = BitConverter.ToUInt32(archive, offset + 18);
			ushort nameLength = BitConverter.ToUInt16(archive, offset + 26);
			ushort extraLength = BitConverter.ToUInt16(archive, offset + 28);
			string name = Encoding.UTF8.GetString(archive, offset + 30, nameLength);

			if (compressedSize == 0xffffffff)
			{
				compressedSize = BitConverter.ToInt64(archive, offset + 30 + nameLength + 12);
			}

			int payload = offset + 30 + nameLength + extraLength;

			if (method == 8)
			{
				using MemoryStream source = new(archive, payload, (int)compressedSize, writable: false);
				using CountingStream counter = new(source);
				using (DeflateStream stream = new(counter, CompressionMode.Decompress))
				{
					stream.CopyTo(Stream.Null);
				}

				Assert.AreEqual(compressedSize, counter.BytesRead, $"Entry {name} has {compressedSize - counter.BytesRead} bytes after the end of its deflate stream");
			}

			offset = payload + (int)compressedSize;
		}

		Assert.IsTrue(offset > 0, "No local file headers found");
	}
}
