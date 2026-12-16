// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using AutomationUtils;
using EpicGames.Core;
using EpicGames.Serialization;
using Microsoft.Extensions.Logging;
using System;
using System.Buffers;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Net.Http;
using System.Threading;
using System.Threading.Channels;
using System.Threading.Tasks;
using UnrealBuildTool;
using static AutomationScripts.Oplog.OplogChunkAssigner;

namespace AutomationScripts.Oplog
{
#nullable enable
	/// <summary>
	/// Reads cooked package entries from the Zen store oplog via HTTP.
	/// The oplog is served as CompactBinary (application/x-ue-cb).
	/// </summary>
	public sealed class OplogReader
	{
		private readonly string _socketHostNameAndPort;
		private readonly ZenOplogReader _zenOplog;
		private readonly Dictionary<string, OplogEntry> _keyToOplogEntry = new Dictionary<string, OplogEntry>();
		// Prefix-style entries (IsStartsWithKey()): each parses every op whose key starts with Prefix. Consulted
		// only when an op key has no exact match in _keyToOplogEntry, exact-key path stays preferred.
		private readonly List<(string Prefix, string TypeName)> _startsWithOplogEntries = new List<(string, string)>();

		public static HttpClient? HttpClient { get; private set; }

		/// <param name="host">Zen server hostname (e.g. "localhost").</param>
		/// <param name="port">Zen server port (e.g. 8558).</param>
		/// <param name="projectId">Zen project ID.</param>
		/// <param name="oplogId">Zen oplog ID.</param>
		public OplogReader(string SocketHostNameAndPort, string HttpHostNameAndPort, string projectId, string oplogId, ConfigHierarchy? gameIni)
		{
			_socketHostNameAndPort = SocketHostNameAndPort;

			if (gameIni != null)
			{
				if (gameIni.GetArray("/Script/UnrealEd.ProjectPackagingSettings", "OplogEntry", out List<string>? OplogEndCookMetadatas))
				{
					foreach (string className in OplogEndCookMetadatas)
					{
						OplogEntry? newOplogPackageMetadata = OplogEntry.CreateClass(className);
						if (newOplogPackageMetadata != null)
						{
							if (newOplogPackageMetadata is PackageOplogEntry)
							{
								// PackageOplogEntry has a custom loading with no set key. The key is the packageName for the individual package.
								continue;
							}
							string prefix = newOplogPackageMetadata.StartsWithKey();
							if (!string.IsNullOrEmpty(prefix))
							{
								_startsWithOplogEntries.Add((prefix, className));
							}
							else
							{
								string newKey = newOplogPackageMetadata.GetKey();
								if (string.IsNullOrEmpty(newKey))
								{
									throw new BuildException($"OplogEntry '{className}' must override GetKey() or StartsWithKey().");
								}
								if (_keyToOplogEntry.ContainsKey(newKey))
								{
									OplogEntry existingOplogPackageMeta = _keyToOplogEntry[newKey];
									throw new BuildException($"Existing OplogEndCookMetadata looking for the same key '{existingOplogPackageMeta.GetType().Name}'");
								}
								_keyToOplogEntry.Add(newKey, newOplogPackageMetadata);
							}
						}
					}
				}
				PackageOplogEntry._keyToPackageOplogMeta.Clear();
				if (gameIni.GetArray("/Script/UnrealEd.ProjectPackagingSettings", "OplogPackageMetadata", out List<string>? OplogPackageMetadatas))
				{
					foreach (string className in OplogPackageMetadatas)
					{
						OplogEntry? newOplogPackageMetadata = OplogEntry.CreateClass(className);
						if (newOplogPackageMetadata != null)
						{
							string newKey = newOplogPackageMetadata.GetKey();
							if (PackageOplogEntry._keyToPackageOplogMeta.ContainsKey(newKey))
							{
								OplogEntry existingOplogPackageMeta = PackageOplogEntry._keyToPackageOplogMeta[newKey];
								throw new BuildException($"Existing OplogPackageMetadata looking for the same key '{existingOplogPackageMeta.GetType().Name}'");
							}
							PackageOplogEntry._keyToPackageOplogMeta.Add(newKey, newOplogPackageMetadata);
						}
					}
				}
			}

			// A cook's shader library ops decide how its shaders are staged, so they are read whatever the project configures.
			if (!_startsWithOplogEntries.Exists(Entry => string.Equals(Entry.TypeName, nameof(ShaderLibraryOplogEntry), StringComparison.OrdinalIgnoreCase)))
			{
				_startsWithOplogEntries.Add((new ShaderLibraryOplogEntry().StartsWithKey(), nameof(ShaderLibraryOplogEntry)));
			}
			if (!_startsWithOplogEntries.Exists(Entry => string.Equals(Entry.TypeName, nameof(ShaderLibraryIndexOplogEntry), StringComparison.OrdinalIgnoreCase)))
			{
				_startsWithOplogEntries.Add((new ShaderLibraryIndexOplogEntry().StartsWithKey(), nameof(ShaderLibraryIndexOplogEntry)));
			}

			// Two StartsWith prefixes where one is a prefix of the other are ambiguous: an op key
			// starting with the longer prefix also starts with the shorter, so ParseEntries' first-match
			// loop would resolve it by registration order. Reject at load time rather than mis-parse.
			// (Exact-vs-prefix overlap is fine — the exact-key path is always preferred at match time.)
			ValidateStartsWithKeysUnambiguous(_startsWithOplogEntries);

			HttpClient = ZenUtils.CreateHttpClient(_socketHostNameAndPort);
			HttpClient.Timeout = TimeSpan.FromMinutes(20);
			_zenOplog = new ZenOplogReader(HttpClient, SocketHostNameAndPort, HttpHostNameAndPort, projectId, oplogId);
		}

		/// <summary>
		/// Fetches all package entries from the oplog and returns them as raw DTOs.
		/// Entries that do not have a valid <c>packagestoreentry</c> field (e.g. the
		/// "EndCook" sentinel) are silently skipped.
		/// </summary>
		/// <exception cref="AutomationTool.AutomationException">Thrown if the Zen server is unreachable or returns an error.</exception>
		public IReadOnlyList<OplogEntry> ReadEntries(bool ReadRuntimeDependencies = false)
		{
			if (!ZenUtils.IsZenServerRunning(_socketHostNameAndPort))
			{
				throw new AutomationTool.AutomationException(
					$"Zen server is not running at {_socketHostNameAndPort}. " +
					"Ensure a cook has been completed and the Zen server is started.");
			}

			PackageOplogEntry.ReadRuntimeDependencies = ReadRuntimeDependencies;
			List<CbField> entryList = _zenOplog.ReadEntries(bTrimByReferencedSet: true);
			IReadOnlyList<OplogEntry> Entries = ParseEntries(entryList);
			PackageOplogEntry.ReadRuntimeDependencies = false;
			return Entries;
		}

		// ---- Private helpers ----

		// Rejects StartsWith prefixes where one is a prefix of (or equal to) another. ParseEntries matches
		// prefix-style entries with a first-match-wins loop, so an overlapping pair makes the winner depend on
		// registration order — an op key starting with the longer prefix also starts with the shorter one.
		private static void ValidateStartsWithKeysUnambiguous(List<(string Prefix, string TypeName)> startsWithOplogEntries)
		{
			for (int i = 0; i < startsWithOplogEntries.Count; i++)
			{
				for (int j = i + 1; j < startsWithOplogEntries.Count; j++)
				{
					(string prefixA, string typeNameA) = startsWithOplogEntries[i];
					(string prefixB, string typeNameB) = startsWithOplogEntries[j];
					if (prefixA.StartsWith(prefixB, StringComparison.Ordinal) || prefixB.StartsWith(prefixA, StringComparison.Ordinal))
					{
						throw new BuildException($"Ambiguous StartsWithKey oplog entries: '{typeNameA}' (prefix '{prefixA}') overlaps '{typeNameB}' (prefix '{prefixB}'); one prefix is a prefix of the other, so an op key could match both.");
					}
				}
			}
		}

		public string GetBaseOplogURL()
		{
			return _zenOplog.BaseUrl;
		}
		private IReadOnlyList<OplogEntry> ParseEntries(List<CbField> entryList)
		{
			Log.Logger.LogInformation("Parsing entries from oplog...");

			var results = new ConcurrentBag<OplogEntry>();

			string baseOplogUrl = GetBaseOplogURL();

			// The Zen server is the throughput bottleneck here, profiling showed
			// request latency climbs roughly linearly with in-flight concurrency while throughput
			// stays flat, so over-subscribing it is counterproductive (e.g. 512-way was ~2x
			// slower than 32-way). ~32 concurrent downloads is the measured sweet spot.
			const int DownloadConcurrency = 32;

			ThreadPool.GetMinThreads(out int minWorker, out int minIo);
			ThreadPool.SetMinThreads(Math.Max(minWorker, DownloadConcurrency), Math.Max(minIo, DownloadConcurrency));

			var downloadChannel = Channel.CreateUnbounded<PackageOplogEntry>(
				new UnboundedChannelOptions { SingleReader = false, SingleWriter = false });
			ChannelReader<PackageOplogEntry> downloadReader = downloadChannel.Reader;
			ChannelWriter<PackageOplogEntry> downloadWriter = downloadChannel.Writer;

			// Start the async download consumers up front so they drain while parsing proceeds.
			var consumers = new Task[DownloadConcurrency];
			for (int i = 0; i < DownloadConcurrency; i++)
			{
				consumers[i] = Task.Run(async () =>
				{
					await foreach (PackageOplogEntry entry in downloadReader.ReadAllAsync())
					{
						// Read into a pooled buffer to keep GC pressure low across the ~1.75M
						// small attachment responses; return it once ApplyCookArtifacts has
						// copied out the runtime-dependency strings it needs.
						(byte[] buffer, int length, bool pooled) = await OplogEntry.RentAttachmentBytesAsync(baseOplogUrl, entry.PendingCookArtifactsHash);
						try
						{
							if (length > 0)
							{
								entry.ApplyCookArtifacts(new CbObject(new ReadOnlyMemory<byte>(buffer, 0, length)));
							}
						}
						finally
						{
							if (pooled)
							{
								ArrayPool<byte>.Shared.Return(buffer);
							}
						}
					}
				});
			}

			Parallel.ForEach(entryList, entryField =>
			{
				string entryKey = entryField["key"].AsString();

				CbField storeEntry = entryField["packagestoreentry"];
				if (string.IsNullOrEmpty(entryKey))
				{
					Log.Logger.LogDebug("Encountered op with null or empty key. Skipping parsing of this op.");
					return;
				}
				if (storeEntry.HasValue())
				{
					var packageEntry = new PackageOplogEntry();
					if (packageEntry.ParseData(entryField, baseOplogUrl))
					{
						results.Add(packageEntry);
						if (packageEntry.HasPendingCookArtifacts)
						{
							// Queue the deferred attachment download; consumers fill it in.
							downloadWriter.TryWrite(packageEntry);
						}
					}
					else
					{
						Log.Logger.LogWarning($"Failed to parse PackageOplogEntry {entryKey}");
					}
				}
				// Prefer the exact-key match; fall back to a prefix (StartsWith) match so one entry type can
				// consume many ops that share a key prefix (e.g. one "SelectorFile.GFP.<PluginName>" op per GFP).
				string? entryTypeName = null;
				if (_keyToOplogEntry.TryGetValue(entryKey, out OplogEntry? exactTemplate))
				{
					entryTypeName = exactTemplate.GetType().Name;
				}
				else
				{
					foreach ((string prefix, string typeName) in _startsWithOplogEntries)
					{
						if (entryKey.StartsWith(prefix, StringComparison.Ordinal))
						{
							entryTypeName = typeName;
							break;
						}
					}
				}

				if (entryTypeName != null)
				{
					OplogEntry? newEntry = OplogEntry.CreateClass(entryTypeName);
					if (newEntry == null)
					{
						Log.Logger.LogWarning($"Failed to create op for ({entryKey})");
						return;
					}
					if (newEntry.ParseData(entryField, baseOplogUrl))
					{
						results.Add(newEntry);
					}
					else
					{
						Log.Logger.LogInformation($"Unable to parse op {entryKey} of type {entryTypeName}");
					}
				}
				else
				{
					// uncomment for more info.
					// Log.Logger.LogDebug($"Encountered an op not intended to be parsed based upon /Script/UnrealEd.ProjectPackagingSettings. Skipping parsing of this op {entryKey}.");
					return;
				}
			});

			// No more downloads will be queued; let the consumers finish draining.
			downloadWriter.Complete();
			Task.WhenAll(consumers).GetAwaiter().GetResult();

			Log.Logger.LogInformation("Parsed {Count} package entries from oplog.", results.Count);
			List<OplogEntry> returnResults = [.. results];
			returnResults.SortBy( entry => entry.GetKey() );
			return returnResults;
		}
	}
#nullable disable
}
