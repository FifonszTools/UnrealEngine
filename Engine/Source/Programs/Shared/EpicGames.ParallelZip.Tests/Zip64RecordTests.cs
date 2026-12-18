// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.VisualStudio.TestTools.UnitTesting;
using Microsoft.Win32.SafeHandles;
using EpicGames.Core;

namespace EpicGames.ParallelZip.Tests;

/// <summary>
/// Covers the zip64 records, which only appear once a size, an offset or the entry count outruns its thirty-two or
/// sixteen bit field.
/// </summary>
/// <remarks>
/// These use mocked entry plans to trigger zip64 support whilst avoiding writing >4GB files. The one case that's
/// cheap to produce for real, an entry count past the sixteen bit sentinel, is covered end to end at the bottom.
/// </remarks>
[TestClass]
public class Zip64RecordTests
{
	/// <summary>
	/// An entry whose deflated form could pass four gigabytes carries a zip64 record in its local header. The format
	/// requires both sizes to be present there whenever the field appears at all, with the thirty-two bit fields
	/// saturated to point at it.
	/// </summary>
	[TestMethod]
	public async Task LocalHeaderCarriesBothSizesWhenZip64Async()
	{
		const long Length = 5L * 1024 * 1024 * 1024;
		ZipEntryPlan plan = Plan("Huge.bin", Length, zip64Local: true);

		byte[] header = await WriteLocalHeaderAsync(plan);

		Assert.AreEqual(ZipFormat.VersionNeededZip64, BinaryPrimitives.ReadUInt16LittleEndian(header.AsSpan(4)), "Version needed");
		Assert.AreEqual(UInt32.MaxValue, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(18)), "Compressed size should be saturated");
		Assert.AreEqual(UInt32.MaxValue, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(22)), "Uncompressed size should be saturated");
		Assert.AreEqual(ZipFormat.Zip64LocalExtraSize, BinaryPrimitives.ReadUInt16LittleEndian(header.AsSpan(28)), "Extra field length");

		Span<byte> extra = header.AsSpan(ZipFormat.LocalFileHeaderSize + plan.NameBytes.Length);
		Assert.AreEqual(ZipFormat.Zip64ExtraFieldTag, BinaryPrimitives.ReadUInt16LittleEndian(extra), "Extra field tag");
		Assert.AreEqual(ZipFormat.Zip64LocalExtraSize - ZipFormat.ExtraFieldHeaderSize, BinaryPrimitives.ReadUInt16LittleEndian(extra[2..]), "Extra field payload length");
		Assert.AreEqual((ulong)Length, BinaryPrimitives.ReadUInt64LittleEndian(extra[4..]), "Uncompressed size comes first");
		Assert.AreEqual(0UL, BinaryPrimitives.ReadUInt64LittleEndian(extra[12..]), "Compressed size comes second, patched later");
	}

	/// <summary>
	/// An entry small enough to fit must not carry the extra field at all, or every reader has to parse one that says
	/// nothing.
	/// </summary>
	[TestMethod]
	public async Task LocalHeaderHasNoExtraFieldWhenItFitsAsync()
	{
		byte[] header = await WriteLocalHeaderAsync(Plan("Small.bin", 1024, zip64Local: false));

		Assert.AreEqual(ZipFormat.VersionNeededDefault, BinaryPrimitives.ReadUInt16LittleEndian(header.AsSpan(4)));
		Assert.AreEqual(1024u, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(22)));
		Assert.AreEqual(0, BinaryPrimitives.ReadUInt16LittleEndian(header.AsSpan(28)), "There should be no extra field");
	}

	/// <summary>
	/// Once the blocks are written the real sizes go into the extra field, not into the saturated thirty-two bit ones.
	/// </summary>
	[TestMethod]
	public async Task PatchWritesTheRealSizesIntoTheZip64ExtraFieldAsync()
	{
		const long Length = 5L * 1024 * 1024 * 1024;
		const long CompressedSize = 4L * 1024 * 1024 * 1024 + 4096;

		ZipEntryPlan plan = Plan("Huge.bin", Length, zip64Local: true);
		plan.Crc = 0x12345678;
		plan.CompressedSize = CompressedSize;

		byte[] header = await WriteLocalHeaderAsync(plan, patch: true, alignment: 16);
		Assert.AreEqual(0, header.Length % 16);

		Assert.AreEqual(0x12345678u, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(14)), "CRC");
		Assert.AreEqual(UInt32.MaxValue, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(18)), "Compressed size stays saturated");
		Assert.AreEqual(UInt32.MaxValue, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(22)), "Uncompressed size stays saturated");

		Span<byte> extra = header.AsSpan(ZipFormat.LocalFileHeaderSize + plan.NameBytes.Length);
		Assert.AreEqual((ulong)Length, BinaryPrimitives.ReadUInt64LittleEndian(extra[4..]), "Uncompressed size");
		Assert.AreEqual((ulong)CompressedSize, BinaryPrimitives.ReadUInt64LittleEndian(extra[12..]), "Compressed size");
		Assert.AreEqual(ZipFormat.AlignmentExtraFieldTag, BinaryPrimitives.ReadUInt16LittleEndian(extra[ZipFormat.Zip64LocalExtraSize..]));
	}

	/// <summary>
	/// A central directory record only carries the fields that actually overflowed, and they appear in the order the
	/// format fixes: uncompressed size, then compressed size, then the local header offset. Getting that order wrong
	/// produces an archive that still parses but reports the wrong numbers, so each combination is checked.
	/// </summary>
	[TestMethod]
	public void CentralDirectoryCarriesOnlyTheOverflowedFields()
	{
		// Distinct values, so that emitting them in the wrong order is visible rather than self-cancelling.
		const long BigLength = 6L * 1024 * 1024 * 1024;
		const long BigCompressed = 5L * 1024 * 1024 * 1024;
		const long BigOffset = 7L * 1024 * 1024 * 1024;
		const long Small = 4096;

		foreach ((bool length, bool compressed, bool offset) in new[]
		{
			(true, false, false),
			(false, true, false),
			(false, false, true),
			(true, true, false),
			(true, false, true),
			(false, true, true),
			(true, true, true),
		})
		{
			ZipEntryPlan plan = Plan("Entry.bin", length ? BigLength : Small, zip64Local: length);
			plan.CompressedSize = compressed ? BigCompressed : Small;
			plan.LocalHeaderOffset = offset ? BigOffset : Small;

			byte[] header = new byte[ZipFormat.CentralDirectoryHeaderSize];
			byte[] extra = new byte[ZipFormat.Zip64CentralExtraMaxSize];
			int extraLength = ParallelZipWriter.BuildCentralDirectoryHeader(plan, header, extra);

			int expectedFields = (length ? 1 : 0) + (compressed ? 1 : 0) + (offset ? 1 : 0);
			string label = $"length={length} compressed={compressed} offset={offset}";

			Assert.AreEqual(ZipFormat.ExtraFieldHeaderSize + (expectedFields * sizeof(ulong)), extraLength, $"Extra field length for {label}");
			Assert.AreEqual(extraLength, BinaryPrimitives.ReadUInt16LittleEndian(header.AsSpan(30)), $"Recorded extra length for {label}");
			Assert.AreEqual(ZipFormat.Zip64ExtraFieldTag, BinaryPrimitives.ReadUInt16LittleEndian(extra), $"Tag for {label}");
			Assert.AreEqual(extraLength - ZipFormat.ExtraFieldHeaderSize, BinaryPrimitives.ReadUInt16LittleEndian(extra.AsSpan(2)), $"Payload length for {label}");

			// The overflowed fields are saturated in the fixed part and spelled out in the extra, in a fixed order.
			int at = ZipFormat.ExtraFieldHeaderSize;
			if (length)
			{
				Assert.AreEqual(UInt32.MaxValue, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(24)), $"Saturated uncompressed size for {label}");
				Assert.AreEqual((ulong)BigLength, BinaryPrimitives.ReadUInt64LittleEndian(extra.AsSpan(at)), $"Uncompressed size for {label}");
				at += sizeof(ulong);
			}
			else
			{
				Assert.AreEqual((uint)Small, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(24)), $"Inline uncompressed size for {label}");
			}

			if (compressed)
			{
				Assert.AreEqual(UInt32.MaxValue, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(20)), $"Saturated compressed size for {label}");
				Assert.AreEqual((ulong)BigCompressed, BinaryPrimitives.ReadUInt64LittleEndian(extra.AsSpan(at)), $"Compressed size for {label}");
				at += sizeof(ulong);
			}
			else
			{
				Assert.AreEqual((uint)Small, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(20)), $"Inline compressed size for {label}");
			}

			if (offset)
			{
				Assert.AreEqual(UInt32.MaxValue, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(42)), $"Saturated header offset for {label}");
				Assert.AreEqual((ulong)BigOffset, BinaryPrimitives.ReadUInt64LittleEndian(extra.AsSpan(at)), $"Header offset for {label}");
			}
			else
			{
				Assert.AreEqual((uint)Small, BinaryPrimitives.ReadUInt32LittleEndian(header.AsSpan(42)), $"Inline header offset for {label}");
			}
		}
	}

	[TestMethod]
	public void CentralDirectoryHasNoExtraFieldWhenNothingOverflows()
	{
		ZipEntryPlan plan = Plan("Entry.bin", 4096, zip64Local: false);
		plan.CompressedSize = 2048;
		plan.LocalHeaderOffset = 128;

		byte[] header = new byte[ZipFormat.CentralDirectoryHeaderSize];
		byte[] extra = new byte[ZipFormat.Zip64CentralExtraMaxSize];

		Assert.AreEqual(0, ParallelZipWriter.BuildCentralDirectoryHeader(plan, header, extra));
		Assert.AreEqual(0, BinaryPrimitives.ReadUInt16LittleEndian(header.AsSpan(30)));
		Assert.AreEqual(ZipFormat.VersionNeededDefault, BinaryPrimitives.ReadUInt16LittleEndian(header.AsSpan(6)));
	}

	/// <summary>
	/// The zip64 end of central directory record and its locator are written whenever one of the trailing fields cannot
	/// be expressed, and the ordinary record left behind has to saturate the fields the zip64 one now owns.
	/// </summary>
	[TestMethod]
	public void EndOfCentralDirectoryEmitsZip64RecordsWhenNeeded()
	{
		const long CentralDirectoryOffset = 5L * 1024 * 1024 * 1024;
		const long CentralDirectorySize = 8192;
		const long TrailerOffset = CentralDirectoryOffset + CentralDirectorySize;

		ZipEntryPlan[] plans = [Plan("Entry.bin", 4096, zip64Local: false)];

		byte[] buffer = new byte[ZipFormat.Zip64EndOfCentralDirectorySize + ZipFormat.Zip64EndOfCentralDirectoryLocatorSize + ZipFormat.EndOfCentralDirectorySize];
		int length = ParallelZipWriter.BuildEndOfCentralDirectory(buffer, plans, TrailerOffset, CentralDirectoryOffset, CentralDirectorySize);

		Assert.AreEqual(buffer.Length, length, "All three records should be present");

		// Zip64 end of central directory record.
		Assert.AreEqual(ZipFormat.Zip64EndOfCentralDirectorySignature, BinaryPrimitives.ReadUInt32LittleEndian(buffer));
		Assert.AreEqual((ulong)(ZipFormat.Zip64EndOfCentralDirectorySize - 12), BinaryPrimitives.ReadUInt64LittleEndian(buffer.AsSpan(4)), "Record size excludes its own signature and size field");
		Assert.AreEqual((ulong)plans.Length, BinaryPrimitives.ReadUInt64LittleEndian(buffer.AsSpan(24)), "Entries on this disk");
		Assert.AreEqual((ulong)plans.Length, BinaryPrimitives.ReadUInt64LittleEndian(buffer.AsSpan(32)), "Total entries");
		Assert.AreEqual((ulong)CentralDirectorySize, BinaryPrimitives.ReadUInt64LittleEndian(buffer.AsSpan(40)));
		Assert.AreEqual((ulong)CentralDirectoryOffset, BinaryPrimitives.ReadUInt64LittleEndian(buffer.AsSpan(48)));

		// Locator, which has to point at where that record was written.
		int locator = ZipFormat.Zip64EndOfCentralDirectorySize;
		Assert.AreEqual(ZipFormat.Zip64EndOfCentralDirectoryLocatorSignature, BinaryPrimitives.ReadUInt32LittleEndian(buffer.AsSpan(locator)));
		Assert.AreEqual((ulong)TrailerOffset, BinaryPrimitives.ReadUInt64LittleEndian(buffer.AsSpan(locator + 8)), "Locator must point at the zip64 record");
		Assert.AreEqual(1u, BinaryPrimitives.ReadUInt32LittleEndian(buffer.AsSpan(locator + 16)), "Total disks");

		// The ordinary record saturates what it cannot hold.
		int end = locator + ZipFormat.Zip64EndOfCentralDirectoryLocatorSize;
		Assert.AreEqual(ZipFormat.EndOfCentralDirectorySignature, BinaryPrimitives.ReadUInt32LittleEndian(buffer.AsSpan(end)));
		Assert.AreEqual(UInt32.MaxValue, BinaryPrimitives.ReadUInt32LittleEndian(buffer.AsSpan(end + 16)), "Offset should be saturated");
	}

	/// <summary>
	/// An archive small enough in every dimension must not carry the zip64 trailer, so that readers which predate it
	/// still see an ordinary archive.
	/// </summary>
	[TestMethod]
	public void EndOfCentralDirectoryOmitsZip64RecordsWhenNothingOverflows()
	{
		ZipEntryPlan[] plans = [Plan("Entry.bin", 4096, zip64Local: false)];

		byte[] buffer = new byte[ZipFormat.Zip64EndOfCentralDirectorySize + ZipFormat.Zip64EndOfCentralDirectoryLocatorSize + ZipFormat.EndOfCentralDirectorySize];
		int length = ParallelZipWriter.BuildEndOfCentralDirectory(buffer, plans, 8192, 4096, 4096);

		Assert.AreEqual(ZipFormat.EndOfCentralDirectorySize, length, "Only the ordinary record should be written");
		Assert.AreEqual(ZipFormat.EndOfCentralDirectorySignature, BinaryPrimitives.ReadUInt32LittleEndian(buffer));
		Assert.AreEqual(1, BinaryPrimitives.ReadUInt16LittleEndian(buffer.AsSpan(10)), "Total entries");
	}

	/// <summary>
	/// An entry carrying a zip64 record of its own pulls in the trailer records too, even when the archive itself is
	/// small, because some readers reject a per-entry zip64 field without them.
	/// </summary>
	[TestMethod]
	public void AnEntryNeedingZip64ForcesTheTrailerRecords()
	{
		ZipEntryPlan[] plans = [Plan("Huge.bin", 5L * 1024 * 1024 * 1024, zip64Local: true)];

		byte[] buffer = new byte[ZipFormat.Zip64EndOfCentralDirectorySize + ZipFormat.Zip64EndOfCentralDirectoryLocatorSize + ZipFormat.EndOfCentralDirectorySize];
		int length = ParallelZipWriter.BuildEndOfCentralDirectory(buffer, plans, 8192, 4096, 4096);

		Assert.AreEqual(buffer.Length, length);
		Assert.AreEqual(ZipFormat.Zip64EndOfCentralDirectorySignature, BinaryPrimitives.ReadUInt32LittleEndian(buffer));
	}

	/// <summary>
	/// The one zip64 trigger that is cheap to produce for real: more entries than the sixteen bit count can hold. Every
	/// entry points at the same tiny file, so the archive stays small while the trailer has to go zip64.
	/// </summary>
	[TestMethod]
	public async Task MoreEntriesThanTheSixteenBitCountRoundTripsAsync()
	{
		const int EntryCount = UInt16.MaxValue + 16;

		DirectoryReference tempDir = new(Path.Combine(Path.GetTempPath(), $"Zip64RecordTests-{Guid.NewGuid():N}"));
		try
		{
			DirectoryReference.CreateDirectory(tempDir);
			FileReference source = FileReference.Combine(tempDir, "Source.bin");
			await FileReference.WriteAllBytesAsync(source, Encoding.UTF8.GetBytes("the quick brown fox"), default);

			List<ParallelZipEntry> entries = [.. Enumerable.Range(0, EntryCount).Select(x => new ParallelZipEntry(source, $"Dir{x / 1000:000}/Entry{x:00000}.bin"))];

			FileReference zipFile = FileReference.Combine(tempDir, "Test.zip");
			ParallelZipStats stats = await ParallelZipWriter.CreateAsync(zipFile, entries);
			Assert.AreEqual(EntryCount, stats.EntryCount);

			using ZipArchive archive = await ZipFile.OpenReadAsync(zipFile.FullName, default);
			Assert.AreEqual(EntryCount, archive.Entries.Count, "Reader should see every entry past the sixteen bit sentinel");
			Assert.AreEqual(entries[0].Name, archive.Entries[0].FullName);
			Assert.AreEqual(entries[^1].Name, archive.Entries[^1].FullName);

			// The ordinary record can only say 0xFFFF, so a reader that got the real count must have used the zip64 one.
			byte[] raw = await FileReference.ReadAllBytesAsync(zipFile, default);
			int end = raw.Length - ZipFormat.EndOfCentralDirectorySize;
			Assert.AreEqual(ZipFormat.EndOfCentralDirectorySignature, BinaryPrimitives.ReadUInt32LittleEndian(raw.AsSpan(end)));
			Assert.AreEqual(UInt16.MaxValue, BinaryPrimitives.ReadUInt16LittleEndian(raw.AsSpan(end + 10)), "Ordinary count should be saturated");

			int locator = end - ZipFormat.Zip64EndOfCentralDirectoryLocatorSize;
			Assert.AreEqual(ZipFormat.Zip64EndOfCentralDirectoryLocatorSignature, BinaryPrimitives.ReadUInt32LittleEndian(raw.AsSpan(locator)));

			long zip64At = (long)BinaryPrimitives.ReadUInt64LittleEndian(raw.AsSpan(locator + 8));
			Assert.AreEqual(ZipFormat.Zip64EndOfCentralDirectorySignature, BinaryPrimitives.ReadUInt32LittleEndian(raw.AsSpan((int)zip64At)), "Locator should point at the zip64 record");
			Assert.AreEqual((ulong)EntryCount, BinaryPrimitives.ReadUInt64LittleEndian(raw.AsSpan((int)zip64At + 32)), "Zip64 record should hold the real count");
		}
		finally
		{
			if (DirectoryReference.Exists(tempDir))
			{
				FileUtils.ForceDeleteDirectory(tempDir);
			}
		}
	}

	/// <summary>
	/// An entry plan as the writer would have built it, but with sizes chosen rather than measured.
	/// </summary>
	private static ZipEntryPlan Plan(string name, long length, bool zip64Local)
		=> new()
		{
			File = new FileReference(Path.Combine(Path.GetTempPath(), name)),
			NameBytes = Encoding.UTF8.GetBytes(name),
			Length = length,
			ChunkCount = 1,
			Method = ZipFormat.MethodDeflate,
			Level = CompressionLevel.Fastest,
			DosDate = 0x0021,
			Zip64Local = zip64Local,
		};

	/// <summary>
	/// Writes one local header to a scratch file and hands back its bytes, optionally after the size patch.
	/// </summary>
	private static async Task<byte[]> WriteLocalHeaderAsync(ZipEntryPlan plan, bool patch = false, int alignment = 1)
	{
		FileReference file = new(Path.Combine(Path.GetTempPath(), $"Zip64RecordTests-{Guid.NewGuid():N}.bin"));
		try
		{
			byte[] scratch = new byte[ZipFormat.MaxLocalHeaderSize + ParallelZipWriter.GetMaxAlignmentPadding(alignment)];

			using (SafeFileHandle handle = File.OpenHandle(file.FullName, FileMode.Create, FileAccess.Write, FileShare.None, FileOptions.None))
			{
				await using ZipOutputBuffer output = new(handle);
				await ParallelZipWriter.WriteLocalHeaderAsync(output, plan, scratch, alignment, CancellationToken.None);
				if (patch)
				{
					await ParallelZipWriter.PatchLocalHeaderAsync(output, plan, new byte[2 * sizeof(ulong)], CancellationToken.None);
				}

				// Disposal discards rather than commits, as it does for the writer, so the flush has to be explicit here too.
				await output.FlushAsync(CancellationToken.None);
			}

			return await FileReference.ReadAllBytesAsync(file, default);
		}
		finally
		{
			if (FileReference.Exists(file))
			{
				FileUtils.ForceDeleteFile(file);
			}
		}
	}
}
