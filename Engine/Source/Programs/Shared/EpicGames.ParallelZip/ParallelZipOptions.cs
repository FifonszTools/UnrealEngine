// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace EpicGames.ParallelZip;

/// <summary>
/// Tuning parameters for <see cref="ParallelZipWriter"/>. How hard to compress is a property of each
/// <see cref="ParallelZipEntry"/> rather than of the archive.
/// </summary>
/// <param name="MaxWorkers">Number of threads used to read and compress data. Zero uses one per logical core.</param>
/// <param name="ChunkSize">
/// Size of the blocks that files are split into for compression. Smaller blocks spread a large file over more threads,
/// but cost one output write each; measured over a 35GB archive, four megabyte blocks were around 1.6x faster than one
/// megabyte blocks, and anything larger made no further difference. Must be at least
/// <see cref="ParallelZipWriter.MinChunkSize"/>, and small enough that the worst case compressed size of one block still
/// fits in an <see cref="System.Int32"/>.
/// </param>
/// <param name="QueueDepth">
/// Number of compressed blocks that may be queued ahead of the writer, per worker. Peak memory is
/// <paramref name="MaxWorkers"/> * <paramref name="ChunkSize"/> * (<paramref name="QueueDepth"/> + 1), since each worker
/// also holds one block of input. Queuing deeper only helps when the writer is being starved of data, and measurement
/// over a 35GB archive found depths of two and four no faster than one while costing proportionately more memory, so
/// raise this only if the stats report the writer stalling.
/// </param>
/// <param name="StoredEntryAlignment">Byte alignment of uncompressed entry data. One leaves the local headers unpadded.</param>
public sealed record ParallelZipOptions(
	int MaxWorkers = 0,
	int ChunkSize = 4 * 1024 * 1024,
	int QueueDepth = 1,
	int StoredEntryAlignment = 1);
