// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System;
using System.Buffers.Binary;
using System.Collections.Generic;
using System.Diagnostics;
using System.Diagnostics.CodeAnalysis;
using System.IO;
using System.IO.Compression;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Win32.SafeHandles;
using EpicGames.Core;

namespace EpicGames.ParallelZip;

/// <summary>
/// Writes a zip archive with both intra- and inter-file parallelism.
/// </summary>
/// <remarks>
/// <see cref="ZipArchive"/> compresses entries one at a time on the thread that writes them, which caps throughput at the
/// speed of a single deflate stream regardless of how many cores are available. This writer instead splits the input into
/// fixed size blocks, compresses those blocks on a pool of worker threads, and concatenates the results.
///
/// Concatenation is possible because a block is terminated with a sync flush rather than a final block, which pads the
/// deflate stream to a byte boundary without ending it. This is the same technique pigz uses. Each block starts with an
/// empty history window, so the compression ratio is fractionally worse than a single stream would give; at the default
/// block size the difference is well under a tenth of a percent.
///
/// The archive is written strictly front to back apart from a twelve byte patch to each local header once the CRC and
/// compressed size of its entry are known, so the output is an ordinary zip file with no data descriptors. Zip64 records
/// are emitted where the format requires them.
/// </remarks>
/// <seealso href="https://zlib.net/pigz/">pigz, which parallelises gzip the same way</seealso>
/// <seealso href="https://pkware.cachefly.net/webdocs/casestudies/APPNOTE.TXT">PKWARE APPNOTE.TXT, the zip format specification</seealso>
public static class ParallelZipWriter
{
	/// <summary>
	/// Smallest permitted block size. Deflate's history window is 32KB, so blocks below this lose a noticeable amount of
	/// compression ratio for no gain in parallelism.
	/// </summary>
	public const int MinChunkSize = 64 * 1024;

	/// <summary>
	/// Offset of the CRC field within a local file header, which is where the patch after an entry's data begins.
	/// </summary>
	private const int LocalHeaderCrcOffset = 14;

	/// <summary>
	/// Largest patch applied to a local header: the two eight byte sizes of a zip64 extra field.
	/// </summary>
	private const int MaxPatchSize = 2 * sizeof(ulong);

	/// <summary>Largest stored entry alignment whose padding always fits in the local extra field beside a zip64 extra field.</summary>
	public const int MaxStoredEntryAlignment = UInt16.MaxValue - ZipFormat.Zip64LocalExtraSize - ZipFormat.AlignmentExtraFieldSize + 1;

	/// <summary>Maximum extra bytes per stored entry, including the alignment field itself.</summary>
	public static int GetMaxAlignmentPadding(int alignment) => alignment > 1 ? ZipFormat.AlignmentExtraFieldSize + alignment - 1 : 0;

	/// <summary>
	/// Writes a zip archive containing the given entries.
	/// </summary>
	/// <param name="outputFile">Archive to create, overwriting any existing file</param>
	/// <param name="entries">Entries to add, in the order they should appear in the archive</param>
	/// <param name="options">Tuning parameters, or null for the defaults</param>
	/// <param name="cancellationToken">Cancellation token for the operation</param>
	/// <returns>Timings and sizes for the completed archive</returns>
	public static async Task<ParallelZipStats> CreateAsync(FileReference outputFile, IReadOnlyList<ParallelZipEntry> entries, ParallelZipOptions? options = null, CancellationToken cancellationToken = default)
	{
		ArgumentNullException.ThrowIfNull(outputFile);
		ArgumentNullException.ThrowIfNull(entries);

		options ??= new ParallelZipOptions();
		ArgumentOutOfRangeException.ThrowIfLessThan(options.ChunkSize, MinChunkSize, "options.ChunkSize");

		// A block's compressed output lives in a MemoryStream, whose capacity is an int, so the worst case deflated size of
		// a block has to stay representable as one. Without this the capacity below wraps negative.
		if (ZipFormat.DeflateUpperBound(options.ChunkSize) > Int32.MaxValue)
		{
			throw new ArgumentOutOfRangeException("options.ChunkSize", options.ChunkSize,
				"Block size is too large: the worst case compressed size of a single block has to fit in an Int32.");
		}

		ArgumentOutOfRangeException.ThrowIfNegative(options.MaxWorkers, "options.MaxWorkers");
		ArgumentOutOfRangeException.ThrowIfLessThan(options.QueueDepth, 1, "options.QueueDepth");
		ArgumentOutOfRangeException.ThrowIfLessThan(options.StoredEntryAlignment, 1, "options.StoredEntryAlignment");
		ArgumentOutOfRangeException.ThrowIfGreaterThan(options.StoredEntryAlignment, MaxStoredEntryAlignment,"options.StoredEntryAlignment");

		int chunkSize = options.ChunkSize;
		int requestedWorkers = options.MaxWorkers > 0 ? options.MaxWorkers : Environment.ProcessorCount;

		long requestedSlots = (long)requestedWorkers * options.QueueDepth;
		ArgumentOutOfRangeException.ThrowIfGreaterThan(requestedSlots, Array.MaxLength, "options.MaxWorkers * options.QueueDepth");

		Stopwatch timer = Stopwatch.StartNew();

		ZipEntryPlan[] plans = BuildPlans(entries, chunkSize);

		// Both a worker and a queue slot cost a block sized buffer, so sizing them for the core count when the archive has
		// fewer blocks than that just commits memory nothing will ever use. Zipping one small file on a machine with many
		// cores would otherwise reserve hundreds of megabytes to compress a single block.
		long totalChunks = 0;
		foreach (ZipEntryPlan plan in plans)
		{
			totalChunks += plan.ChunkCount;
		}

		int workerCount = (int)Math.Clamp(totalChunks, 1, requestedWorkers);
		int slotCount = (int)Math.Clamp(totalChunks, 1, (long)workerCount * options.QueueDepth);

		DirectoryReference.CreateDirectory(outputFile.Directory);
		if (FileReference.Exists(outputFile))
		{
			FileUtils.ForceDeleteFile(outputFile);
		}

		await using ZipCompressionPipeline pipeline = new(plans, chunkSize, slotCount, workerCount, cancellationToken);

		long compressedSize;
		try
		{
			// Asynchronous is required for RandomAccess.WriteAsync to issue real overlapped I/O rather than blocking a pool thread.
			using SafeFileHandle output = File.OpenHandle(outputFile.FullName, FileMode.Create, FileAccess.Write, FileShare.None, FileOptions.Asynchronous);

			pipeline.Start();
			compressedSize = await WriteArchiveAsync(output, plans, pipeline, options.StoredEntryAlignment, cancellationToken);
		}
		catch
		{
			// Any archive that was already at this path was deleted before the write began, so abandoning the write without
			// this would replace the caller's good archive with a run of local headers and no central directory. The handle
			// above is closed as the exception unwinds past its scope, which is what makes the file deletable here.
			DeleteIncompleteOutput(outputFile);
			throw;
		}

		timer.Stop();

		long uncompressedSize = 0;
		foreach (ZipEntryPlan plan in plans)
		{
			uncompressedSize += plan.Length;
		}

		return new ParallelZipStats(
			plans.Length,
			uncompressedSize,
			compressedSize,
			workerCount,
			timer.Elapsed,
			pipeline.WriterStallTime,
			pipeline.ReaderStallTime);
	}

	private static ZipEntryPlan[] BuildPlans(IReadOnlyList<ParallelZipEntry> entries, int chunkSize)
	{
		ZipEntryPlan[] plans = new ZipEntryPlan[entries.Count];

		// Every size has to be known before the first header can be laid out, so this pass gates the whole pipeline.
		// Spreading the stat calls over the cores measured 214ms down to 33ms for a twenty thousand file tree on
		// Windows. At a few thousand files it saves only tens of milliseconds, but it scales with the file count.
		Parallel.For(0, entries.Count, idx =>
		{
			ParallelZipEntry entry = entries[idx];
			FileInfo info = entry.File.ToFileInfo();
			if (!info.Exists)
			{
				throw new FileNotFoundException($"Unable to add {entry.File} to archive", entry.File.FullName);
			}

			byte[] nameBytes = Encoding.UTF8.GetBytes(entry.Name);
			if (nameBytes.Length > UInt16.MaxValue)
			{
				throw new ArgumentException($"Entry name is too long for a zip archive: {entry.Name}", nameof(entries));
			}

			(ushort dosDate, ushort dosTime) = ZipFormat.ToDosDateTime(info.LastWriteTime);

			plans[idx] = new ZipEntryPlan
			{
				File = entry.File,
				NameBytes = nameBytes,
				ExternalAttributes = entry.ExternalAttributes,
				Length = info.Length,
				ChunkCount = (int)((info.Length + chunkSize - 1) / chunkSize),
				Method = (entry.CompressionLevel == CompressionLevel.NoCompression || info.Length == 0) ? ZipFormat.MethodStore : ZipFormat.MethodDeflate,
				Level = entry.CompressionLevel,
				Flags = ZipFormat.IsAscii(nameBytes) ? (ushort)0 : ZipFormat.Utf8NameFlag,
				DosDate = dosDate,
				DosTime = dosTime,
				Zip64Local = ZipFormat.DeflateUpperBound(info.Length) >= UInt32.MaxValue,
			};
		});

		return plans;
	}

	/// <summary>
	/// Removes an archive that was abandoned partway through being written.
	/// </summary>
	/// <remarks>
	/// This runs while an exception is propagating, so a failure to delete is swallowed: reporting it would replace the
	/// reason the archive was abandoned with a complaint about the tidying up afterwards, and the caller can do nothing
	/// useful with the latter. The file left behind in that case is no worse than the one this exists to remove.
	/// </remarks>
	[SuppressMessage("Design", "CA1031:Do not catch general exception types", Justification = "Nothing may escape a best effort cleanup running inside a catch block")]
	private static void DeleteIncompleteOutput(FileReference outputFile)
	{
		try
		{
			if (FileReference.Exists(outputFile))
			{
				FileUtils.ForceDeleteFile(outputFile);
			}
		}
		catch (Exception)
		{
			// Every exception, deliberately. Listing the I/O types would not be enough: FileUtils reports a failed delete
			// as WrappedFileOrDirectoryException, which derives straight from Exception, so it would slip past them and
			// escape this catch block to displace the caller's real error.
		}
	}

	private static async Task<long> WriteArchiveAsync(SafeFileHandle output, ZipEntryPlan[] plans, ZipCompressionPipeline pipeline, int storedEntryAlignment, CancellationToken cancellationToken)
	{
		await using ZipOutputBuffer buffer = new(output);

		// Sized for the largest header the format can express, so every entry reuses it and none has to allocate.
		byte[] header = new byte[ZipFormat.MaxLocalHeaderSize + GetMaxAlignmentPadding(storedEntryAlignment)];
		byte[] patch = new byte[MaxPatchSize];

		foreach (ZipEntryPlan plan in plans)
		{
			plan.LocalHeaderOffset = buffer.Position;
			await WriteLocalHeaderAsync(buffer, plan, header, plan.Method == ZipFormat.MethodStore ? storedEntryAlignment : 1, cancellationToken);

			uint crc = 0;
			long compressedSize = 0;

			for (int chunk = 0; chunk < plan.ChunkCount; chunk++)
			{
				ZipChunkSlot slot = await pipeline.AcquireAsync();
				try
				{
					await buffer.WriteAsync(slot.Output.GetBuffer().AsMemory(0, slot.Result.OutputLength), cancellationToken);
					compressedSize += slot.Result.OutputLength;
					crc = chunk == 0 ? slot.Result.Crc : Crc32Combiner.Combine(crc, slot.Result.Crc, slot.Job.Length);
				}
				finally
				{
					slot.Free.Release();
				}
			}

			plan.Crc = crc;
			plan.CompressedSize = compressedSize;
			await PatchLocalHeaderAsync(buffer, plan, patch, cancellationToken);
		}

		// Every block the writer consumed was checked as it was acquired, the archive's last one included, so this catches
		// only a failure recorded after that point: the reader finishing badly once its final block had already been taken,
		// for instance. That window is narrow enough that no test reaches it, and the check is kept because the cost of
		// missing it is an archive whose trailer is written over a truncated entry and which reports success.
		pipeline.ThrowIfFailed();

		long centralDirectoryOffset = buffer.Position;
		await WriteCentralDirectoryAsync(buffer, plans, cancellationToken);
		await WriteEndOfCentralDirectoryAsync(buffer, plans, centralDirectoryOffset, buffer.Position - centralDirectoryOffset, cancellationToken);

		await buffer.FlushAsync(cancellationToken);
		return buffer.Position;
	}

	internal static async ValueTask WriteLocalHeaderAsync(ZipOutputBuffer output, ZipEntryPlan plan, byte[] scratch, int alignment, CancellationToken cancellationToken)
	{
		int extraLength = plan.Zip64Local ? ZipFormat.Zip64LocalExtraSize : 0;
		int totalLength = ZipFormat.LocalFileHeaderSize + plan.NameBytes.Length + extraLength;
		long dataOffset = output.Position + totalLength;
		int alignmentLength = 0;
		if (alignment > 1 && dataOffset % alignment != 0)
		{
			// The alignment field follows any ZIP64 sizes so their patch offsets stay fixed.
			alignmentLength = ZipFormat.AlignmentExtraFieldSize;
			alignmentLength += (int)((alignment - (dataOffset + alignmentLength) % alignment) % alignment);
			extraLength += alignmentLength;
			if (extraLength > UInt16.MaxValue)
			{
				throw new InvalidDataException($"Cannot align '{plan.File}' to {alignment} bytes within the ZIP extra field limit.");
			}
			totalLength += alignmentLength;
		}
		Span<byte> span = scratch.AsSpan(0, totalLength);

		BinaryPrimitives.WriteUInt32LittleEndian(span, ZipFormat.LocalFileHeaderSignature);
		BinaryPrimitives.WriteUInt16LittleEndian(span[4..], plan.Zip64Local ? ZipFormat.VersionNeededZip64 : ZipFormat.VersionNeededDefault);
		BinaryPrimitives.WriteUInt16LittleEndian(span[6..], plan.Flags);
		BinaryPrimitives.WriteUInt16LittleEndian(span[8..], plan.Method);
		BinaryPrimitives.WriteUInt16LittleEndian(span[10..], plan.DosTime);
		BinaryPrimitives.WriteUInt16LittleEndian(span[12..], plan.DosDate);

		// Patched in once the entry's blocks have all been written.
		BinaryPrimitives.WriteUInt32LittleEndian(span[14..], 0);
		BinaryPrimitives.WriteUInt32LittleEndian(span[18..], plan.Zip64Local ? UInt32.MaxValue : 0);
		BinaryPrimitives.WriteUInt32LittleEndian(span[22..], plan.Zip64Local ? UInt32.MaxValue : (uint)plan.Length);

		BinaryPrimitives.WriteUInt16LittleEndian(span[26..], (ushort)plan.NameBytes.Length);
		BinaryPrimitives.WriteUInt16LittleEndian(span[28..], (ushort)extraLength);

		plan.NameBytes.CopyTo(span[ZipFormat.LocalFileHeaderSize..]);

		if (plan.Zip64Local)
		{
			Span<byte> extra = span[(ZipFormat.LocalFileHeaderSize + plan.NameBytes.Length)..];
			BinaryPrimitives.WriteUInt16LittleEndian(extra, ZipFormat.Zip64ExtraFieldTag);
			BinaryPrimitives.WriteUInt16LittleEndian(extra[2..], ZipFormat.Zip64LocalExtraSize - ZipFormat.ExtraFieldHeaderSize);
			BinaryPrimitives.WriteUInt64LittleEndian(extra[ZipFormat.ExtraFieldHeaderSize..], (ulong)plan.Length);
			BinaryPrimitives.WriteUInt64LittleEndian(extra[(ZipFormat.ExtraFieldHeaderSize + sizeof(ulong))..], 0);
		}

		if (alignmentLength > 0)
		{
			Span<byte> field = span[^alignmentLength..];
			BinaryPrimitives.WriteUInt16LittleEndian(field, ZipFormat.AlignmentExtraFieldTag);
			BinaryPrimitives.WriteUInt16LittleEndian(field[2..], (ushort)(alignmentLength - ZipFormat.ExtraFieldHeaderSize));
			BinaryPrimitives.WriteUInt16LittleEndian(field[4..], (ushort)alignment);
			field[ZipFormat.AlignmentExtraFieldSize..].Clear();
		}

		await output.WriteAsync(scratch.AsMemory(0, totalLength), cancellationToken);
	}

	/// <summary>
	/// Fills in the CRC and compressed size of an entry's local header, now that its blocks have all been written.
	/// </summary>
	/// <param name="output">Archive being written</param>
	/// <param name="plan">Entry to patch</param>
	/// <param name="scratch">Reusable buffer, at least <see cref="MaxPatchSize"/> bytes</param>
	/// <param name="cancellationToken">Cancellation token for the operation</param>
	internal static async ValueTask PatchLocalHeaderAsync(ZipOutputBuffer output, ZipEntryPlan plan, byte[] scratch, CancellationToken cancellationToken)
	{
		if (plan.Zip64Local)
		{
			BinaryPrimitives.WriteUInt32LittleEndian(scratch, plan.Crc);
			await output.PatchAsync(plan.LocalHeaderOffset + LocalHeaderCrcOffset, scratch.AsMemory(0, sizeof(uint)), cancellationToken);

			// The thirty-two bit fields stay saturated; the real sizes live in the zip64 extra field.
			BinaryPrimitives.WriteUInt64LittleEndian(scratch, (ulong)plan.Length);
			BinaryPrimitives.WriteUInt64LittleEndian(scratch.AsSpan(sizeof(ulong)), (ulong)plan.CompressedSize);

			long extraDataOffset = plan.LocalHeaderOffset + ZipFormat.LocalFileHeaderSize + plan.NameBytes.Length + ZipFormat.ExtraFieldHeaderSize;
			await output.PatchAsync(extraDataOffset, scratch.AsMemory(0, 2 * sizeof(ulong)), cancellationToken);
		}
		else
		{
			BinaryPrimitives.WriteUInt32LittleEndian(scratch, plan.Crc);
			BinaryPrimitives.WriteUInt32LittleEndian(scratch.AsSpan(sizeof(uint)), (uint)plan.CompressedSize);
			BinaryPrimitives.WriteUInt32LittleEndian(scratch.AsSpan(2 * sizeof(uint)), (uint)plan.Length);
			await output.PatchAsync(plan.LocalHeaderOffset + LocalHeaderCrcOffset, scratch.AsMemory(0, 3 * sizeof(uint)), cancellationToken);
		}
	}

	private static async ValueTask WriteCentralDirectoryAsync(ZipOutputBuffer output, ZipEntryPlan[] plans, CancellationToken cancellationToken)
	{
		byte[] header = new byte[ZipFormat.CentralDirectoryHeaderSize];
		byte[] extra = new byte[ZipFormat.Zip64CentralExtraMaxSize];

		foreach (ZipEntryPlan plan in plans)
		{
			// Laying out the record is a separate method because a Span cannot be held across an await.
			int extraLength = BuildCentralDirectoryHeader(plan, header, extra);

			await output.WriteAsync(header, cancellationToken);
			await output.WriteAsync(plan.NameBytes, cancellationToken);
			if (extraLength > 0)
			{
				await output.WriteAsync(extra.AsMemory(0, extraLength), cancellationToken);
			}
		}
	}

	/// <summary>
	/// Lays out one central directory record, returning the length of its extra field.
	/// </summary>
	internal static int BuildCentralDirectoryHeader(ZipEntryPlan plan, Span<byte> header, Span<byte> extra)
	{
		int extraLength = 0;
		bool zip64Length = plan.Length >= UInt32.MaxValue;
		bool zip64CompressedSize = plan.CompressedSize >= UInt32.MaxValue;
		bool zip64Offset = plan.LocalHeaderOffset >= UInt32.MaxValue;

		if (zip64Length || zip64CompressedSize || zip64Offset)
		{
			// Only the fields that overflowed are present, in the order the format fixes them in.
			int payload = ZipFormat.ExtraFieldHeaderSize;
			if (zip64Length)
			{
				BinaryPrimitives.WriteUInt64LittleEndian(extra[payload..], (ulong)plan.Length);
				payload += sizeof(ulong);
			}
			if (zip64CompressedSize)
			{
				BinaryPrimitives.WriteUInt64LittleEndian(extra[payload..], (ulong)plan.CompressedSize);
				payload += sizeof(ulong);
			}
			if (zip64Offset)
			{
				BinaryPrimitives.WriteUInt64LittleEndian(extra[payload..], (ulong)plan.LocalHeaderOffset);
				payload += sizeof(ulong);
			}

			BinaryPrimitives.WriteUInt16LittleEndian(extra, ZipFormat.Zip64ExtraFieldTag);
			BinaryPrimitives.WriteUInt16LittleEndian(extra[2..], (ushort)(payload - ZipFormat.ExtraFieldHeaderSize));
			extraLength = payload;
		}

		bool zip64 = extraLength > 0 || plan.Zip64Local;

		BinaryPrimitives.WriteUInt32LittleEndian(header, ZipFormat.CentralDirectoryHeaderSignature);
		BinaryPrimitives.WriteUInt16LittleEndian(header[4..], ZipFormat.VersionMadeBy(plan.ExternalAttributes));
		BinaryPrimitives.WriteUInt16LittleEndian(header[6..], zip64 ? ZipFormat.VersionNeededZip64 : ZipFormat.VersionNeededDefault);
		BinaryPrimitives.WriteUInt16LittleEndian(header[8..], plan.Flags);
		BinaryPrimitives.WriteUInt16LittleEndian(header[10..], plan.Method);
		BinaryPrimitives.WriteUInt16LittleEndian(header[12..], plan.DosTime);
		BinaryPrimitives.WriteUInt16LittleEndian(header[14..], plan.DosDate);
		BinaryPrimitives.WriteUInt32LittleEndian(header[16..], plan.Crc);
		BinaryPrimitives.WriteUInt32LittleEndian(header[20..], zip64CompressedSize ? UInt32.MaxValue : (uint)plan.CompressedSize);
		BinaryPrimitives.WriteUInt32LittleEndian(header[24..], zip64Length ? UInt32.MaxValue : (uint)plan.Length);
		BinaryPrimitives.WriteUInt16LittleEndian(header[28..], (ushort)plan.NameBytes.Length);
		BinaryPrimitives.WriteUInt16LittleEndian(header[30..], (ushort)extraLength);
		BinaryPrimitives.WriteUInt16LittleEndian(header[32..], 0);
		BinaryPrimitives.WriteUInt16LittleEndian(header[34..], 0);
		BinaryPrimitives.WriteUInt16LittleEndian(header[36..], 0);
		BinaryPrimitives.WriteUInt32LittleEndian(header[38..], (uint)plan.ExternalAttributes);
		BinaryPrimitives.WriteUInt32LittleEndian(header[42..], zip64Offset ? UInt32.MaxValue : (uint)plan.LocalHeaderOffset);

		return extraLength;
	}

	private static async ValueTask WriteEndOfCentralDirectoryAsync(ZipOutputBuffer output, ZipEntryPlan[] plans, long centralDirectoryOffset, long centralDirectorySize, CancellationToken cancellationToken)
	{
		byte[] trailer = new byte[ZipFormat.Zip64EndOfCentralDirectorySize + ZipFormat.Zip64EndOfCentralDirectoryLocatorSize + ZipFormat.EndOfCentralDirectorySize];
		int length = BuildEndOfCentralDirectory(trailer, plans, output.Position, centralDirectoryOffset, centralDirectorySize);
		await output.WriteAsync(trailer.AsMemory(0, length), cancellationToken);
	}

	/// <summary>
	/// Lays out the records that close the archive, returning how many bytes they occupy.
	/// </summary>
	/// <param name="buffer">Buffer to write into</param>
	/// <param name="plans">Every entry in the archive</param>
	/// <param name="trailerOffset">Offset these records will be written at</param>
	/// <param name="centralDirectoryOffset">Offset the central directory starts at</param>
	/// <param name="centralDirectorySize">Size of the central directory</param>
	internal static int BuildEndOfCentralDirectory(Span<byte> buffer, ZipEntryPlan[] plans, long trailerOffset, long centralDirectoryOffset, long centralDirectorySize)
	{
		// The format only requires the zip64 records once one of the end of central directory fields overflows. They are
		// also emitted whenever an entry carries a zip64 record of its own, because some readers reject those otherwise.
		bool zip64 = plans.Length >= UInt16.MaxValue
			|| centralDirectoryOffset >= UInt32.MaxValue
			|| centralDirectorySize >= UInt32.MaxValue
			|| Array.Exists(plans, x => x.Zip64Local || x.Length >= UInt32.MaxValue || x.CompressedSize >= UInt32.MaxValue || x.LocalHeaderOffset >= UInt32.MaxValue);

		int length = 0;

		if (zip64)
		{
			Span<byte> record = buffer[length..];
			BinaryPrimitives.WriteUInt32LittleEndian(record, ZipFormat.Zip64EndOfCentralDirectorySignature);
			BinaryPrimitives.WriteUInt64LittleEndian(record[4..], ZipFormat.Zip64EndOfCentralDirectorySize - 12);
			BinaryPrimitives.WriteUInt16LittleEndian(record[12..], ZipFormat.ArchiveVersionMadeBy);
			BinaryPrimitives.WriteUInt16LittleEndian(record[14..], ZipFormat.VersionNeededZip64);
			BinaryPrimitives.WriteUInt32LittleEndian(record[16..], 0);
			BinaryPrimitives.WriteUInt32LittleEndian(record[20..], 0);
			BinaryPrimitives.WriteUInt64LittleEndian(record[24..], (ulong)plans.Length);
			BinaryPrimitives.WriteUInt64LittleEndian(record[32..], (ulong)plans.Length);
			BinaryPrimitives.WriteUInt64LittleEndian(record[40..], (ulong)centralDirectorySize);
			BinaryPrimitives.WriteUInt64LittleEndian(record[48..], (ulong)centralDirectoryOffset);
			length += ZipFormat.Zip64EndOfCentralDirectorySize;

			// The zip64 end of central directory record is the first thing written at this offset.
			Span<byte> locator = buffer[length..];
			BinaryPrimitives.WriteUInt32LittleEndian(locator, ZipFormat.Zip64EndOfCentralDirectoryLocatorSignature);
			BinaryPrimitives.WriteUInt32LittleEndian(locator[4..], 0);
			BinaryPrimitives.WriteUInt64LittleEndian(locator[8..], (ulong)trailerOffset);
			BinaryPrimitives.WriteUInt32LittleEndian(locator[16..], 1);
			length += ZipFormat.Zip64EndOfCentralDirectoryLocatorSize;
		}

		Span<byte> end = buffer[length..];
		BinaryPrimitives.WriteUInt32LittleEndian(end, ZipFormat.EndOfCentralDirectorySignature);
		BinaryPrimitives.WriteUInt16LittleEndian(end[4..], 0);
		BinaryPrimitives.WriteUInt16LittleEndian(end[6..], 0);
		BinaryPrimitives.WriteUInt16LittleEndian(end[8..], (ushort)Math.Min(plans.Length, UInt16.MaxValue));
		BinaryPrimitives.WriteUInt16LittleEndian(end[10..], (ushort)Math.Min(plans.Length, UInt16.MaxValue));
		BinaryPrimitives.WriteUInt32LittleEndian(end[12..], (uint)Math.Min(centralDirectorySize, UInt32.MaxValue));
		BinaryPrimitives.WriteUInt32LittleEndian(end[16..], (uint)Math.Min(centralDirectoryOffset, UInt32.MaxValue));
		BinaryPrimitives.WriteUInt16LittleEndian(end[20..], 0);
		length += ZipFormat.EndOfCentralDirectorySize;

		return length;
	}
}
